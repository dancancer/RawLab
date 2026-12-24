#include "codecs/hdr/hdr_heif.h"
#include "sony2fuji/pixel_limits.h"
#include "base/cpu_executor.h"
#include "base/parallel_pixels.h"
#include "base/processing_cancellation.h"
#include "codecs/hdr/hdr_metadata.h"
#include "codecs/hdr/hdr_heif_color.h"
#include <libheif/heif.h>
#include <libheif/heif_properties.h>
#include <libheif/heif_items.h>
#include <lcms2.h>
#include <ultrahdr/gainmapmetadata.h>
#include <ultrahdr/gainmapmath.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <thread>

namespace sony2fuji::hdr {
namespace {
void checked(heif_error error) {
    if (error.code!=heif_error_Ok)
        throw Error(error.code==heif_error_Memory_allocation_error ? RenderStatus::OutOfMemory : RenderStatus::ProcessingError,
            error.code==heif_error_Memory_allocation_error ? kHdrReasonOutOfMemory : kHdrReasonMalformedAux,
            kHdrFieldSource, error.message ? error.message : "HEIF decoding failed");
}
[[noreturn]] void invalid(const char* message) {
    throw Error(RenderStatus::ProcessingError, kHdrReasonMalformedAux, kHdrFieldSource, message);
}
[[noreturn]] void unsupported(uint32_t reason,const char* message) {
    throw Error(RenderStatus::Unsupported, reason, kHdrFieldSource, message);
}
using Context=std::unique_ptr<heif_context,decltype(&heif_context_free)>;
using Handle=std::unique_ptr<heif_image_handle,decltype(&heif_image_handle_release)>;
using Image=std::unique_ptr<heif_image,decltype(&heif_image_release)>;
struct File {
    Context context{nullptr,heif_context_free}; Handle primary{nullptr,heif_image_handle_release},gain{nullptr,heif_image_handle_release};
    std::vector<uint8_t> exif,icc;
    std::unique_ptr<ultrahdr::uhdr_gainmap_metadata_ext_t> iso;
    uint32_t gainColor=0;
    uint32_t toneMapItem=0;
    HDRSourceInfo info{};
};
Context contextFromMemory(const void* data,size_t size) {
    Context context(heif_context_alloc(),heif_context_free);
    if (!context) throw std::bad_alloc();
    auto* limits=heif_context_get_security_limits(context.get());
    limits->max_image_size_pixels=kMaxSourcePixels;
    heif_context_set_max_decoding_threads(context.get(), CpuExecutor::subBudget());
    checked(heif_context_read_from_memory_without_copy(context.get(),data,size,nullptr));
    return context;
}
float appleMetadata(const heif_image_handle* handle) {
    const int count=heif_image_handle_get_number_of_metadata_blocks(handle,"mime");
    if (count<1 || count>32) invalid("Missing Apple gain-map metadata");
    std::array<heif_item_id,32> ids{}; heif_image_handle_get_list_of_metadata_block_IDs(handle,"mime",ids.data(),count);
    bool found=false; float headroom=0;
    for (int i=0;i<count;++i) {
        const auto* type=heif_image_handle_get_metadata_content_type(handle,ids[i]);
        if (!type || std::strcmp(type,"application/rdf+xml")) continue;
        const size_t size=heif_image_handle_get_metadata_size(handle,ids[i]);
        if (!size || size>1024*1024) invalid("Invalid Apple gain-map XMP size");
        std::vector<uint8_t> bytes(size); checked(heif_image_handle_get_metadata(handle,ids[i],bytes.data()));
        const char* name="http://ns.apple.com/HDRGainMap/1.0/";
        if (std::search(bytes.begin(),bytes.end(),name,name+std::strlen(name))==bytes.end()) continue;
        if (found) invalid("Ambiguous Apple gain-map XMP");
        headroom=appleXMPHeadroom(bytes.data(),bytes.size()); found=true;
    }
    if (!found) invalid("Missing Apple gain-map XMP description"); return headroom;
}
bool findISO(File& file) {
    const auto* context=file.context.get(); const auto primary=heif_image_handle_get_item_id(file.primary.get());
    const int count=heif_context_get_number_of_items(context);
    if (count<1 || count>65536) invalid("Invalid HEIF item table");
    std::vector<heif_item_id> ids(count); heif_context_get_list_of_item_IDs(context,ids.data(),count);
    bool found=false;
    for (auto id:ids) if (heif_item_get_item_type(context,id)==heif_fourcc('t','m','a','p')) {
        bool associated=false; heif_item_id gainID=0;int dimgCount=0;
        for (int index=0;index<32;++index) {
            uint32_t type=0; heif_item_id* references=nullptr;
            const size_t length=heif_context_get_item_references(context,id,index,&type,&references);
            if (!length) break;
            if(type==heif_fourcc('d','i','m','g'))dimgCount++;
            if (type==heif_fourcc('d','i','m','g') && length==2 && references[0]==primary && references[1]!=primary) {
                if (associated) { heif_release_item_references(context,&references); invalid("Ambiguous ISO gain-map association"); }
                associated=true; gainID=references[1];
            }
            heif_release_item_references(context,&references);
        }
        if (!associated) continue;
        if(dimgCount!=1)invalid("Ambiguous ISO derived image inputs");
        if (found) invalid("Multiple ISO gain-map descriptions");
        size_t size=0; checked(heif_item_get_item_data(context,id,nullptr,nullptr,&size));
        if (size<2 || size>4096) invalid("Invalid ISO gain-map description size");
        uint8_t* bytes=nullptr; checked(heif_item_get_item_data(context,id,nullptr,&bytes,&size));
        std::vector<uint8_t> payload(bytes,bytes+size); heif_release_item_data(context,&bytes);
        if (payload[0]!=0) unsupported(kHdrReasonUnsupportedVersion,"Unsupported HEIF tone-map version");
        payload.erase(payload.begin()); ultrahdr::uhdr_gainmap_metadata_frac fractions;
        auto result=ultrahdr::uhdr_gainmap_metadata_frac::decodeGainmapMetadata(payload,&fractions);
        if (result.error_code!=UHDR_CODEC_OK) invalid("Invalid ISO gain-map description");
        file.iso=std::make_unique<ultrahdr::uhdr_gainmap_metadata_ext_t>("1.0");
        result=ultrahdr::uhdr_gainmap_metadata_frac::gainmapMetadataFractionToFloat(&fractions,file.iso.get());
        if (result.error_code!=UHDR_CODEC_OK) invalid("Invalid ISO gain-map fractions");
        auto& m=*file.iso;
        if (!std::isfinite(m.hdr_capacity_min) || !std::isfinite(m.hdr_capacity_max) || m.hdr_capacity_min<1 || m.hdr_capacity_max<=m.hdr_capacity_min)
            invalid("Invalid ISO gain-map capacity");
        for (int c=0;c<3;++c) if (!std::isfinite(m.min_content_boost[c]) || !std::isfinite(m.max_content_boost[c]) ||
            !std::isfinite(m.gamma[c]) || !std::isfinite(m.offset_sdr[c]) || !std::isfinite(m.offset_hdr[c]) ||
            m.min_content_boost[c]<=0 || m.max_content_boost[c]<m.min_content_boost[c] || m.gamma[c]<=0)
            invalid("Invalid ISO gain-map channel parameters");
        heif_image_handle* gain=nullptr; checked(heif_context_get_image_handle(file.context.get(),gainID,&gain)); file.gain.reset(gain);
        file.toneMapItem=id;
        file.info.protocol=kHdrProtocolIso;
        file.info.contentHeadroom=std::max({1.0f,m.max_content_boost[0],m.max_content_boost[1],m.max_content_boost[2]});
        found=true;
    }
    return found;
}
std::vector<uint8_t> exif(const heif_image_handle* handle) {
    const int count=heif_image_handle_get_number_of_metadata_blocks(handle,"Exif");
    if (count<=0) return {};
    std::vector<heif_item_id> ids(static_cast<size_t>(std::min(count,32)));
    const int got=heif_image_handle_get_list_of_metadata_block_IDs(handle,"Exif",ids.data(),int(ids.size()));
    for (int i=0;i<got;++i) {
        const size_t size=heif_image_handle_get_metadata_size(handle,ids[i]);
        if (size<4 || size>1024*1024) continue;
        std::vector<uint8_t> bytes(size);
        if (heif_image_handle_get_metadata(handle,ids[i],bytes.data()).code!=heif_error_Ok) continue;
        const size_t offset=size_t(bytes[0])<<24|size_t(bytes[1])<<16|size_t(bytes[2])<<8|bytes[3];
        if (offset>size-4) continue;
        size_t at=4+offset;
        if (size-at>=6 && std::memcmp(bytes.data()+at,"Exif\0\0",6)==0) at+=6;
        if (size-at>=8) return {bytes.begin()+at,bytes.end()};
    }
    return {};
}
uint32_t orientation(const heif_context* context,const heif_image_handle* handle) {
    const auto id=heif_image_handle_get_item_id(handle);
    const int count=heif_item_get_transformation_properties(context,id,nullptr,0);
    if (count<0 || count>16) invalid("Invalid HEIF transformations");
    std::array<heif_property_id,16> properties{};
    heif_item_get_transformation_properties(context,id,properties.data(),count);
    std::array<std::array<int,2>,3> points={{{0,0},{1,0},{0,1}}};
    for (int i=0;i<count;++i) {
        const auto property=properties[i]; const auto type=heif_item_get_property_type(context,id,property);
        if (type==heif_item_property_type_transform_rotation) {
            const int rotation=heif_item_get_property_transform_rotation_ccw(context,id,property);
            if (rotation<0 || rotation%90) invalid("Invalid HEIF rotation");
            for (int step=0;step<rotation/90;++step) for (auto& p:points) p={p[1],1-p[0]};
        } else if (type==heif_item_property_type_transform_mirror) {
            const auto direction=heif_item_get_property_transform_mirror(context,id,property);
            if (direction==heif_transform_mirror_direction_invalid) invalid("Invalid HEIF mirror");
            for (auto& p:points) if (direction==heif_transform_mirror_direction_horizontal) p[0]=1-p[0]; else p[1]=1-p[1];
        }
    }
    static const std::array<std::array<std::array<int,2>,3>,8> expected={{{{{0,0},{1,0},{0,1}}},{{{1,0},{0,0},{1,1}}},
        {{{1,1},{0,1},{1,0}}},{{{0,1},{1,1},{0,0}}},{{{0,0},{0,1},{1,0}}},{{{1,0},{1,1},{0,0}}},
        {{{1,1},{1,0},{0,1}}},{{{0,1},{0,0},{1,1}}}}};
    for (uint32_t i=0;i<8;++i) if (points==expected[i]) return i+1;
    invalid("HEIF orientation is not representable");
}
File open(const void* data,size_t size) {
    File file; file.context=contextFromMemory(data,size);
    if (heif_context_get_number_of_top_level_images(file.context.get())!=1) unsupported(kHdrReasonUnsupportedProtocol,"HEIF requires one primary image");
    heif_image_handle* primary=nullptr; checked(heif_context_get_primary_image_handle(file.context.get(),&primary)); file.primary.reset(primary);
    const int width=heif_image_handle_get_ispe_width(primary),height=heif_image_handle_get_ispe_height(primary);
    if (width<=0 || height<=0 || uint64_t(width)*height>kMaxSourcePixels) invalid("HEIF exceeds source pixel budget");
    if (heif_image_handle_has_alpha_channel(primary)) unsupported(kHdrReasonUnsupportedColor,"HDR source must be opaque");
    file.info.width=width; file.info.height=height;
    file.info.container=kHdrContainerHeif; file.info.orientation=orientation(file.context.get(),primary);
    const bool iso=findISO(file);
    const int count=heif_image_handle_get_number_of_auxiliary_images(primary,LIBHEIF_AUX_IMAGE_FILTER_OMIT_ALPHA|LIBHEIF_AUX_IMAGE_FILTER_OMIT_DEPTH);
    if (count<0 || count>32) invalid("Invalid HEIF auxiliary image count");
    std::array<heif_item_id,32> ids{};
    heif_image_handle_get_list_of_auxiliary_image_IDs(primary,LIBHEIF_AUX_IMAGE_FILTER_OMIT_ALPHA|LIBHEIF_AUX_IMAGE_FILTER_OMIT_DEPTH,ids.data(),count);
    for (int i=0;i<count;++i) {
        heif_image_handle* aux=nullptr; checked(heif_image_handle_get_auxiliary_image_handle(primary,ids[i],&aux)); Handle owner(aux,heif_image_handle_release);
        const char* type=nullptr; checked(heif_image_handle_get_auxiliary_type(aux,&type));
        const bool apple=type && std::strcmp(type,"urn:com:apple:photo:2020:aux:hdrgainmap")==0;
        heif_image_handle_release_auxiliary_type(aux,&type);
        if (apple && !iso) { if (file.gain) invalid("Ambiguous Apple gain maps"); file.gain=std::move(owner); }
    }
    if (!file.gain) {
        const auto* begin=static_cast<const uint8_t*>(data);
        for (const auto* marker:{"urn:iso:std:iso:ts:21496:-1","urn:com:apple:photo:2020:aux:hdrgainmap","tmap"})
            if (std::search(begin,begin+size,marker,marker+std::strlen(marker))!=begin+size)
                unsupported(kHdrReasonUnsupportedProtocol,"Unsupported HEIF gain-map association");
        unsupported(kHdrReasonNotHdr,"HEIF contains no HDR gain map");
    }
    const int mapWidth=heif_image_handle_get_ispe_width(file.gain.get()),mapHeight=heif_image_handle_get_ispe_height(file.gain.get());
    if (mapWidth<=0 || mapHeight<=0 || uint64_t(mapWidth)*mapHeight>kMaxSourcePixels) invalid("Invalid Apple gain-map dimensions");
    file.exif=exif(primary);
    if (!iso) {
        const float xmpHeadroom=appleMetadata(file.gain.get());
        file.info.contentHeadroom=xmpHeadroom ? xmpHeadroom : appleHeadroom(file.exif.data(),file.exif.size());
        file.info.protocol=kHdrProtocolApple;
    }
    file.info.headroomKind=kHdrHeadroomDeclared;
    file.icc=heifRGBProfile(primary);
    file.info.colorDescription=iccColorDescription(file.icc.data(),file.icc.size());
    if (!file.info.colorDescription) unsupported(kHdrReasonUnsupportedColor,"Unsupported HEIF RGB profile");
    if (iso) {
        if(file.iso->use_base_cg)file.gainColor=file.info.colorDescription;
        else {const auto alternate=heifItemRGBProfile(data,size,file.toneMapItem);file.gainColor=iccColorDescription(alternate.data(),alternate.size());}
        if (!file.gainColor) unsupported(kHdrReasonUnsupportedColor,"ISO gain map has no supported alternate gamut");
    }
    return file;
}
Image decode(const heif_image_handle* handle,bool mono,uint32_t longEdge,
             heif_chroma rgbChroma=heif_chroma_interleaved_RRGGBB_LE,bool bilinearChroma=false) {
    auto* options=heif_decoding_options_alloc(); if (!options) throw std::bad_alloc();
    const auto owner=std::unique_ptr<heif_decoding_options,decltype(&heif_decoding_options_free)>(options,heif_decoding_options_free);
    options->ignore_transformations=0; options->strict_decoding=1; options->convert_hdr_to_8bit=0;
    if (bilinearChroma) {
        options->color_conversion_options.preferred_chroma_upsampling_algorithm = heif_chroma_upsampling_bilinear;
        options->color_conversion_options.only_use_preferred_chroma_algorithm = 1;
    }
    heif_image* decoded=nullptr;
    checked(heif_decode_image(handle,&decoded,mono ? heif_colorspace_monochrome : heif_colorspace_RGB,
        mono ? heif_chroma_monochrome : rgbChroma,options));
    Image result(decoded,heif_image_release);
    const auto channel=mono ? heif_channel_Y : heif_channel_interleaved;
    const int width=heif_image_get_width(decoded,channel),height=heif_image_get_height(decoded,channel);
    if (width<=0 || height<=0) invalid("Invalid decoded HEIF canvas");
    if (longEdge && uint32_t(std::max(width,height))>longEdge) {
        const double scale=double(longEdge)/std::max(width,height); heif_image* scaled=nullptr;
        checked(heif_image_scale_image(decoded,&scaled,std::max(1,int(std::lround(width*scale))),std::max(1,int(std::lround(height*scale))),nullptr));
        result.reset(scaled);
    }
    return result;
}

DecodedSDRImage decodeSDR(const void* data,size_t size,bool* gainMapBase=nullptr) {
    auto context=contextFromMemory(data,size);
    heif_image_handle* primary=nullptr;
    checked(heif_context_get_primary_image_handle(context.get(),&primary));
    const Handle primaryOwner(primary,heif_image_handle_release);
    const int auxiliaryCount=heif_image_handle_get_number_of_auxiliary_images(
        primary,LIBHEIF_AUX_IMAGE_FILTER_OMIT_ALPHA|LIBHEIF_AUX_IMAGE_FILTER_OMIT_DEPTH);
    if (auxiliaryCount<0 || auxiliaryCount>32)
        invalid("Invalid HEIF auxiliary image count");
    std::array<heif_item_id,32> auxiliaryIds{};
    heif_image_handle_get_list_of_auxiliary_image_IDs(primary,
        LIBHEIF_AUX_IMAGE_FILTER_OMIT_ALPHA|LIBHEIF_AUX_IMAGE_FILTER_OMIT_DEPTH,
        auxiliaryIds.data(),auxiliaryCount);
    for (int i=0;i<auxiliaryCount;++i) {
        heif_image_handle* auxiliary=nullptr;
        checked(heif_image_handle_get_auxiliary_image_handle(primary,auxiliaryIds[i],&auxiliary));
        const Handle owner(auxiliary,heif_image_handle_release);
        const char* type=nullptr;
        checked(heif_image_handle_get_auxiliary_type(auxiliary,&type));
        const bool gainMap=type && std::strcmp(type,"urn:com:apple:photo:2020:aux:hdrgainmap")==0;
        heif_image_handle_release_auxiliary_type(auxiliary,&type);
        if (gainMap) {
            if (!gainMapBase) unsupported(kHdrReasonUnsupportedProtocol,"HDR HEIF requires HDR import");
            *gainMapBase=true;
        }
    }
    const int itemCount=heif_context_get_number_of_items(context.get());
    if (itemCount<0 || itemCount>65536)
        invalid("Invalid HEIF item table");
    std::vector<heif_item_id> itemIds(static_cast<size_t>(itemCount));
    heif_context_get_list_of_item_IDs(context.get(),itemIds.data(),itemCount);
    for (const auto item : itemIds)
        if (heif_item_get_item_type(context.get(),item)==heif_fourcc('t','m','a','p')) {
            if (!gainMapBase) unsupported(kHdrReasonUnsupportedProtocol,"HDR HEIF requires HDR import");
            *gainMapBase=true;
        }
    if (heif_image_handle_has_alpha_channel(primary))
        unsupported(kHdrReasonUnsupportedColor,"SDR HEIF must be opaque");
    const int lumaBits=heif_image_handle_get_luma_bits_per_pixel(primary);
    if (lumaBits!=8 && lumaBits!=10 && lumaBits!=12)
        unsupported(kHdrReasonUnsupportedColor,"SDR HEIF requires 8-bit, 10-bit, or 12-bit samples");
    const bool highBit=lumaBits>8;
    const int width=heif_image_handle_get_ispe_width(primary);
    const int height=heif_image_handle_get_ispe_height(primary);
    const uint64_t nativePixels=uint64_t(std::max(width,0))*std::max(height,0);
    if (!nativePixels || nativePixels>kMaxSourcePixels)
        invalid("HEIF exceeds source pixel budget");
    admitMemory(nativePixels*(highBit ? 48u : 32u));
    heif_color_profile_nclx* nclxCheck = nullptr;
    if (heif_image_handle_get_nclx_color_profile(primary, &nclxCheck).code == heif_error_Ok && nclxCheck) {
        const auto transfer = nclxCheck->transfer_characteristics;
        heif_nclx_color_profile_free(nclxCheck);
        if (transfer == heif_transfer_characteristic_ITU_R_BT_2100_0_PQ ||
            transfer == heif_transfer_characteristic_ITU_R_BT_2100_0_HLG) {
            unsupported(kHdrReasonUnsupportedColor, "HDR HEIF transfer requires HDR import");
        }
    }
    auto profile=heifRGBProfile(primary,true);
    if (!profile.empty()) {
        if (auto* checkProfile = cmsOpenProfileFromMem(profile.data(), uint32_t(profile.size()))) {
            uint8_t cicp[12]{};
            const cmsUInt32Number cicpSize = cmsReadRawTag(
                checkProfile, static_cast<cmsTagSignature>(0x63696370u), cicp, sizeof(cicp));
            cmsCloseProfile(checkProfile);
            if (cicpSize >= 12 && (cicp[9] == 16u || cicp[9] == 18u)) {
                unsupported(kHdrReasonUnsupportedColor, "HDR HEIF ICC CICP transfer requires HDR import");
            }
        }
    }
    auto decoded=decode(primary,false,0,highBit ? heif_chroma_interleaved_RRGGBB_LE : heif_chroma_interleaved_RGB,true);
    const int decodedWidth=heif_image_get_width(decoded.get(),heif_channel_interleaved);
    const int decodedHeight=heif_image_get_height(decoded.get(),heif_channel_interleaved);
    int stride=0;
    const auto* pixels=heif_image_get_plane_readonly(decoded.get(),heif_channel_interleaved,&stride);
    const int64_t minRowBytes=int64_t(decodedWidth)*(highBit ? 6 : 3);
    if (decodedWidth<=0 || decodedHeight<=0 || !pixels || stride<minRowBytes)
        invalid("Invalid decoded SDR HEIF canvas");
    const int sampleBits=highBit ? heif_image_get_bits_per_pixel_range(decoded.get(),heif_channel_interleaved) : 8;
    if (highBit && (sampleBits<8 || sampleBits>16))
        invalid("Unsupported SDR HEIF sample depth");
    const uint64_t outputPixels=uint64_t(decodedWidth)*decodedHeight;
    const size_t outPixelBytes=highBit ? 8u : 4u;
    if (outputPixels>std::numeric_limits<uint64_t>::max()/outPixelBytes)
        invalid("HEIF exceeds output pixel budget");

    auto sourceProfile=profile.empty() ? nullptr : cmsOpenProfileFromMem(profile.data(),uint32_t(profile.size()));
    auto destinationProfile=sourceProfile ? cmsCreate_sRGBProfile() : nullptr;
    const cmsUInt32Number cmsFormat=highBit ? TYPE_RGB_16 : TYPE_RGB_8;
    auto transform=sourceProfile && destinationProfile ? cmsCreateTransform(sourceProfile,cmsFormat,
        destinationProfile,cmsFormat,INTENT_RELATIVE_COLORIMETRIC,0) : nullptr;
    if (sourceProfile) cmsCloseProfile(sourceProfile);
    if (destinationProfile) cmsCloseProfile(destinationProfile);
    if (!profile.empty() && !transform)
        unsupported(kHdrReasonUnsupportedColor,"Cannot convert HEIF ICC profile to sRGB");
    const auto cleanup=std::unique_ptr<std::remove_pointer_t<cmsHTRANSFORM>,decltype(&cmsDeleteTransform)>(transform,cmsDeleteTransform);
    DecodedSDRImage result;
    result.width=static_cast<uint32_t>(decodedWidth);
    result.height=static_cast<uint32_t>(decodedHeight);
    result.bitsPerComponent=highBit ? 16 : 8;
    result.pixels.resize(static_cast<size_t>(outputPixels)*outPixelBytes);
    if (highBit) {
        const uint32_t maxSample=(1u<<sampleBits)-1u;
        std::vector<uint16_t> rowRgb(size_t(decodedWidth)*3);
        std::vector<uint16_t> convertedRgb(transform ? size_t(decodedWidth)*3 : 0);
        for (int y=0;y<decodedHeight;++y) {
            const auto* src=pixels+size_t(y)*stride;
            for (int x=0;x<decodedWidth;++x) {
                for (int c=0;c<3;++c) {
                    const uint32_t raw=uint32_t(src[size_t(x)*6+c*2])|(uint32_t(src[size_t(x)*6+c*2+1])<<8);
                    rowRgb[size_t(x)*3+c]=sampleBits==16 ? uint16_t(raw)
                        : uint16_t((std::min(raw,maxSample)*65535u+maxSample/2u)/maxSample);
                }
            }
            const uint16_t* finalRgb=rowRgb.data();
            if (transform) {
                cmsDoTransform(transform,rowRgb.data(),convertedRgb.data(),decodedWidth);
                finalRgb=convertedRgb.data();
            }
            auto* dst=result.pixels.data()+size_t(y)*decodedWidth*8;
            for (int x=0;x<decodedWidth;++x) {
                const uint16_t vals[4]={finalRgb[size_t(x)*3],finalRgb[size_t(x)*3+1],finalRgb[size_t(x)*3+2],65535u};
                for (int c=0;c<4;++c) {
                    dst[size_t(x)*8+c*2]=uint8_t(vals[c]&0xFFu);
                    dst[size_t(x)*8+c*2+1]=uint8_t(vals[c]>>8);
                }
            }
        }
        return result;
    }
    std::vector<uint8_t> convertedRow(transform ? size_t(decodedWidth)*3 : 0);
    for (int y=0;y<decodedHeight;++y) {
        const auto* rgb=pixels+size_t(y)*stride;
        if (transform) {
            cmsDoTransform(transform,rgb,convertedRow.data(),decodedWidth);
            rgb=convertedRow.data();
        }
        auto* rgba=result.pixels.data()+size_t(y)*decodedWidth*4;
        for (int x=0;x<decodedWidth;++x) {
            std::copy_n(rgb,3,rgba);
            rgba[3]=255;
            rgb+=3;
            rgba+=4;
        }
    }
    return result;
}
}

HDRSourceInfo probeHEIF(const void* data,size_t size) { return open(data,size).info; }
std::vector<uint8_t> heifExif(const void* data,size_t size) { return open(data,size).exif; }
DecodedSDRImage decodeSDRHEIFBytes(const void* data, size_t size) {
    if (!data || !size || size > 512ull * 1024 * 1024)
        throw Error(RenderStatus::IoError, kHdrReasonInputIo,
            kHdrFieldPath, "HEIF compressed input exceeds the file budget");
    admitMemory(static_cast<uint64_t>(size) * 2);
    return decodeSDR(data, size);
}
DecodedSDRImage decodeSDRHEIFFile(const char* path, bool* gainMap) {
    if (gainMap) *gainMap=false;
    if (!path || !*path)
        throw Error(RenderStatus::InvalidArgument,kHdrReasonInputIo,
            kHdrFieldPath,"HEIF input path is empty");
    const auto filePath=std::filesystem::u8path(path);
    std::error_code error;
    if (!std::filesystem::is_regular_file(filePath,error) || error)
        throw Error(RenderStatus::IoError,kHdrReasonInputIo,
            kHdrFieldPath,"HEIF input is not a readable regular file");
    const auto size=std::filesystem::file_size(filePath,error);
    if (error || !size || size>512ull*1024*1024)
        throw Error(RenderStatus::IoError,kHdrReasonInputIo,
            kHdrFieldPath,"HEIF compressed input exceeds the file budget");
    admitMemory(size*3);
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    std::ifstream input(filePath,std::ios::binary);
    if (!input.read(reinterpret_cast<char*>(bytes.data()),static_cast<std::streamsize>(size)))
        throw Error(RenderStatus::IoError,kHdrReasonInputIo,
            kHdrFieldPath,"Cannot read HEIF source");
    return decodeSDR(bytes.data(),bytes.size(),gainMap);
}
DecodedImage decodeHEIF(const void* data,size_t size,uint32_t edge) {
    auto file=open(data,size);
    // HEVC 仍完整解码两个 item；不能按缩小输出或只按 primary 估算原图和参考帧。
    const uint64_t nativePixels=uint64_t(file.info.width)*file.info.height;
    const uint64_t gainPixels=uint64_t(heif_image_handle_get_ispe_width(file.gain.get()))*heif_image_handle_get_ispe_height(file.gain.get());
    const double scale=edge && std::max(file.info.width,file.info.height)>edge ? double(edge)/std::max(file.info.width,file.info.height) : 1;
    const uint64_t outputPixels=uint64_t(std::max(1l,std::lround(file.info.width*scale)))*std::max(1l,std::lround(file.info.height*scale));
    admitMemory((nativePixels+gainPixels)*16+outputPixels*48);
    heif_colorspace gainSpace;heif_chroma gainChroma;
    checked(heif_image_handle_get_preferred_decoding_colorspace(file.gain.get(),&gainSpace,&gainChroma));
    const bool mono=!file.iso || gainSpace==heif_colorspace_monochrome;
    auto base=decode(file.primary.get(),false,edge); auto map=decode(file.gain.get(),mono,edge);
    const int width=heif_image_get_width(base.get(),heif_channel_interleaved),height=heif_image_get_height(base.get(),heif_channel_interleaved);
    const auto mapChannel=mono ? heif_channel_Y : heif_channel_interleaved;
    const int mapWidth=heif_image_get_width(map.get(),mapChannel),mapHeight=heif_image_get_height(map.get(),mapChannel);
    const int bits=heif_image_get_bits_per_pixel_range(base.get(),heif_channel_interleaved);
    const int mapBits=heif_image_get_bits_per_pixel_range(map.get(),mapChannel);
    if (bits<8 || bits>16 || mapBits<8 || mapBits>16 || (!file.iso && mapBits!=8)) invalid("Unsupported HEIF sample depth");
    int stride=0,mapStride=0; const auto* pixels=heif_image_get_plane_readonly(base.get(),heif_channel_interleaved,&stride);
    const auto* gain=heif_image_get_plane_readonly(map.get(),mapChannel,&mapStride);
    if (!pixels || !gain || stride<int64_t(width)*6 || mapStride<int64_t(mapWidth)*(mono ? (mapBits>8 ? 2 : 1) : 6)) invalid("Invalid HEIF pixel storage");
    DecodedImage output; output.info=file.info; output.pixels.sdr=ImageData(width,height);
    auto profile=cmsOpenProfileFromMem(file.icc.data(),uint32_t(file.icc.size()));
    const cmsCIExyY white{.3127,.3290,1}; const cmsCIExyYTRIPLE primaries{{.64,.33,1},{.3,.6,1},{.15,.06,1}};
    auto* curve=cmsBuildGamma(nullptr,1); cmsToneCurve* curves[]={curve,curve,curve};
    auto linear=curve ? cmsCreateRGBProfile(&white,&primaries,curves) : nullptr;
    auto transform=profile && linear ? cmsCreateTransform(profile,TYPE_RGB_FLT,linear,TYPE_RGB_FLT,INTENT_RELATIVE_COLORIMETRIC,cmsFLAGS_NOOPTIMIZE|cmsFLAGS_NOCACHE) : nullptr;
    if (curve) cmsFreeToneCurve(curve); if (profile) cmsCloseProfile(profile); if (linear) cmsCloseProfile(linear);
    if (!transform) unsupported(kHdrReasonUnsupportedColor,"Cannot convert HEIF ICC profile");
    const auto cleanup=std::unique_ptr<std::remove_pointer_t<cmsHTRANSFORM>,decltype(&cmsDeleteTransform)>(transform,cmsDeleteTransform);
    const float maximum=float((1u<<bits)-1);
    parallelRowRanges(height, width, [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            for (int x = 0; x < width; ++x) {
                const auto* p = pixels + size_t(y) * stride + size_t(x) * 6;
                output.pixels.sdr.at(x, y) = {
                    float(uint16_t(p[0]) | uint16_t(p[1]) << 8) / maximum,
                    float(uint16_t(p[2]) | uint16_t(p[3]) << 8) / maximum,
                    float(uint16_t(p[4]) | uint16_t(p[5]) << 8) / maximum};
            }
            cmsDoTransform(transform, &output.pixels.sdr.at(0, y), &output.pixels.sdr.at(0, y), width);
        }
    });
    output.pixels.hdr=ImageData(width,height);
    std::unique_ptr<ultrahdr::GainLUT> lookup;
    ultrahdr::ColorTransformFn toApplication=nullptr,toCanonical=nullptr;
    if (file.iso) {
        lookup=std::make_unique<ultrahdr::GainLUT>(file.iso.get());
        const auto gamut=static_cast<uhdr_color_gamut_t>((file.iso->use_base_cg ? file.info.colorDescription : file.gainColor)-1);
        toApplication=ultrahdr::getGamutConversionFn(gamut,UHDR_CG_BT_709);
        toCanonical=ultrahdr::getGamutConversionFn(UHDR_CG_BT_709,gamut);
        if (!toApplication || !toCanonical) unsupported(kHdrReasonUnsupportedColor,"Unsupported ISO application gamut");
    }
    std::array<float,256> inverse709{};
    for(size_t i=0;i<inverse709.size();++i) {const float v=float(i)/255;inverse709[i]=v<.081f ? v/4.5f : std::pow((v+.099f)/1.099f,1/.45f);}
    auto sample=[&](int x,int y,int channel) {
        if (file.iso) {
            const auto* p=gain+size_t(y)*mapStride+size_t(x)*(mono ? (mapBits>8 ? 2 : 1) : 6)+(mono ? 0 : channel*2);
            const auto sample=mono && mapBits<=8 ? uint16_t(p[0]) : uint16_t(p[0])|uint16_t(p[1])<<8;
            return float(sample)/float((1u<<mapBits)-1);
        }
        return inverse709[gain[size_t(y)*mapStride+x]];
    };
    std::atomic<bool> invalidPixels{false};
    parallelRowRanges(height, width, [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            for (int x = 0; x < width; ++x) {
                const float sx = width > 1 ? float(x) * (mapWidth - 1) / (width - 1) : (mapWidth - 1) * .5f;
                const float sy = height > 1 ? float(y) * (mapHeight - 1) / (height - 1) : (mapHeight - 1) * .5f;
                const int x0 = int(sx), y0 = int(sy), x1 = std::min(x0 + 1, mapWidth - 1), y1 = std::min(y0 + 1, mapHeight - 1);
                const float fx = sx - x0, fy = sy - y0;
                auto interpolate = [&](int channel) {
                    const float a = sample(x0, y0, channel), b = sample(x1, y0, channel),
                                c = sample(x0, y1, channel), d = sample(x1, y1, channel);
                    return (a + (b - a) * fx) * (1 - fy) + (c + (d - c) * fx) * fy;
                };
                const auto p = output.pixels.sdr.at(x, y);
                if (file.iso) {
                    const auto result = toCanonical(ultrahdr::applyGainLUT(toApplication({p.r, p.g, p.b}),
                        ultrahdr::Color{interpolate(0), interpolate(1), interpolate(2)}, *lookup, file.iso.get()));
                    if (!std::isfinite(result.r) || !std::isfinite(result.g) || !std::isfinite(result.b))
                        invalidPixels.store(true, std::memory_order_relaxed);
                    output.pixels.hdr.at(x, y) = {result.r, result.g, result.b};
                    continue;
                }
                const float boost = 1 + (file.info.contentHeadroom - 1) * interpolate(0);
                if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b) || !std::isfinite(boost))
                    invalidPixels.store(true, std::memory_order_relaxed);
                output.pixels.hdr.at(x, y) = {p.r * boost, p.g * boost, p.b * boost};
            }
        }
    });
    if(invalidPixels.load())invalid("HEIF contains nonfinite samples");
    return output;
}

HDRRowSource openHEIFRows(std::shared_ptr<std::vector<uint8_t>> bytes, std::function<void()> onFinish) {
    if (!bytes || bytes->empty()) {
        throw Error(RenderStatus::IoError, kHdrReasonInputIo, kHdrFieldPath, "Empty HDR HEIF source");
    }
    struct State {
        std::shared_ptr<std::vector<uint8_t>> bytes;
        File file;
        Image base{nullptr, heif_image_release};
        Image map{nullptr, heif_image_release};
        std::unique_ptr<std::remove_pointer_t<cmsHTRANSFORM>, decltype(&cmsDeleteTransform)> transform{nullptr, cmsDeleteTransform};
        std::unique_ptr<ultrahdr::GainLUT> lookup;
        ultrahdr::ColorTransformFn toApplication = nullptr;
        ultrahdr::ColorTransformFn toCanonical = nullptr;
        std::array<float, 256> inverse709{};
        const uint8_t* pixels = nullptr;
        const uint8_t* gain = nullptr;
        int stride = 0, mapStride = 0;
        int width = 0, height = 0, mapWidth = 0, mapHeight = 0;
        int bits = 0, mapBits = 0;
        bool mono = true;
        bool decoded = false;
        std::function<void()> onFinish;

        void release() noexcept {
            map.reset();
            base.reset();
            pixels = nullptr;
            gain = nullptr;
            transform.reset();
            lookup.reset();
            file.gain.reset();
            file.primary.reset();
            file.context.reset();
            bytes.reset();
            decoded = false;
        }
        ~State() { release(); }

        void decodeIfNeeded() {
            if (decoded) return;
            const uint64_t nativePixels = uint64_t(file.info.width) * file.info.height;
            const uint64_t gainPixels = uint64_t(heif_image_handle_get_ispe_width(file.gain.get())) *
                                        heif_image_handle_get_ispe_height(file.gain.get());
            admitStreamingMemory((nativePixels + gainPixels) * 8 + (64ull << 20));
            heif_colorspace gainSpace;
            heif_chroma gainChroma;
            checked(heif_image_handle_get_preferred_decoding_colorspace(file.gain.get(), &gainSpace, &gainChroma));
            mono = !file.iso || gainSpace == heif_colorspace_monochrome;
            base = decode(file.primary.get(), false, 0);
            map = decode(file.gain.get(), mono, 0);
            width = heif_image_get_width(base.get(), heif_channel_interleaved);
            height = heif_image_get_height(base.get(), heif_channel_interleaved);
            const auto mapChannel = mono ? heif_channel_Y : heif_channel_interleaved;
            mapWidth = heif_image_get_width(map.get(), mapChannel);
            mapHeight = heif_image_get_height(map.get(), mapChannel);
            bits = heif_image_get_bits_per_pixel_range(base.get(), heif_channel_interleaved);
            mapBits = heif_image_get_bits_per_pixel_range(map.get(), mapChannel);
            if (bits < 8 || bits > 16 || mapBits < 8 || mapBits > 16 || (!file.iso && mapBits != 8)) {
                invalid("Unsupported HEIF sample depth");
            }
            pixels = heif_image_get_plane_readonly(base.get(), heif_channel_interleaved, &stride);
            gain = heif_image_get_plane_readonly(map.get(), mapChannel, &mapStride);
            if (!pixels || !gain || stride < int64_t(width) * 6 ||
                mapStride < int64_t(mapWidth) * (mono ? (mapBits > 8 ? 2 : 1) : 6)) {
                invalid("Invalid HEIF pixel storage");
            }
            const uint32_t expectedW = file.info.orientation >= 5 ? file.info.height : file.info.width;
            const uint32_t expectedH = file.info.orientation >= 5 ? file.info.width : file.info.height;
            if (width != int(expectedW) || height != int(expectedH)) {
                invalid("Decoded HEIF canvas differs from metadata");
            }
            decoded = true;
        }
    };

    auto state = std::make_shared<State>();
    state->bytes = std::move(bytes);
    state->file = open(state->bytes->data(), state->bytes->size());
    state->onFinish = std::move(onFinish);

    auto profile = cmsOpenProfileFromMem(state->file.icc.data(), uint32_t(state->file.icc.size()));
    const cmsCIExyY white{.3127, .3290, 1};
    const cmsCIExyYTRIPLE primaries{{.64, .33, 1}, {.3, .6, 1}, {.15, .06, 1}};
    auto* curve = cmsBuildGamma(nullptr, 1);
    cmsToneCurve* curves[] = {curve, curve, curve};
    auto linear = curve ? cmsCreateRGBProfile(&white, &primaries, curves) : nullptr;
    auto xform = profile && linear
        ? cmsCreateTransform(profile, TYPE_RGB_FLT, linear, TYPE_RGB_FLT,
                             INTENT_RELATIVE_COLORIMETRIC, cmsFLAGS_NOOPTIMIZE | cmsFLAGS_NOCACHE)
        : nullptr;
    if (curve) cmsFreeToneCurve(curve);
    if (profile) cmsCloseProfile(profile);
    if (linear) cmsCloseProfile(linear);
    if (!xform) unsupported(kHdrReasonUnsupportedColor, "Cannot convert HEIF ICC profile");
    state->transform.reset(xform);

    if (state->file.iso) {
        state->lookup = std::make_unique<ultrahdr::GainLUT>(state->file.iso.get());
        const auto gamut = static_cast<uhdr_color_gamut_t>(
            (state->file.iso->use_base_cg ? state->file.info.colorDescription : state->file.gainColor) - 1);
        state->toApplication = ultrahdr::getGamutConversionFn(gamut, UHDR_CG_BT_709);
        state->toCanonical = ultrahdr::getGamutConversionFn(UHDR_CG_BT_709, gamut);
        if (!state->toApplication || !state->toCanonical) {
            unsupported(kHdrReasonUnsupportedColor, "Unsupported ISO application gamut");
        }
    }
    for (size_t i = 0; i < state->inverse709.size(); ++i) {
        const float v = float(i) / 255.0f;
        state->inverse709[i] = v < 0.081f ? v / 4.5f : std::pow((v + 0.099f) / 1.099f, 1.0f / 0.45f);
    }

    const uint32_t outW = state->file.info.orientation >= 5 ? state->file.info.height : state->file.info.width;
    const uint32_t outH = state->file.info.orientation >= 5 ? state->file.info.width : state->file.info.height;

    HDRRowSource rows;
    rows.width = outW;
    rows.height = outH;
    rows.read = [state](bool hdr, uint32_t first, uint32_t count, RGB* output) {
        checkProcessingCancellation();
        if (!output || !count || count > 256 || first > uint32_t(state->file.info.orientation >= 5 ? state->file.info.width : state->file.info.height)) {
            throw std::invalid_argument("Invalid complete HDR HEIF source row range");
        }
        if (!state->bytes || !state->file.primary || !state->file.gain) {
            throw std::runtime_error("HEIF stream source already finished");
        }
        state->decodeIfNeeded();
        if (first > uint32_t(state->height) || count > uint32_t(state->height) - first) {
            throw std::invalid_argument("Invalid complete HDR HEIF source row range");
        }
        if (hdr && !state->gain) {
            throw std::runtime_error("HEIF gain-map plane already released");
        }
        const float maximum = float((1u << state->bits) - 1);
        std::atomic<bool> invalidPixels{false};
        auto sampleGain = [&](int x, int y, int channel) {
            if (state->file.iso) {
                const auto* p = state->gain + size_t(y) * state->mapStride +
                    size_t(x) * (state->mono ? (state->mapBits > 8 ? 2 : 1) : 6) +
                    (state->mono ? 0 : channel * 2);
                const auto s = state->mono && state->mapBits <= 8
                    ? uint16_t(p[0])
                    : uint16_t(p[0]) | uint16_t(p[1]) << 8;
                return float(s) / float((1u << state->mapBits) - 1);
            }
            return state->inverse709[state->gain[size_t(y) * state->mapStride + x]];
        };
        parallelRowRanges(int(count), state->width, [&](int r0, int r1) {
            for (int r = r0; r < r1; ++r) {
                const int y = int(first) + r;
                RGB* dstRow = output + size_t(r) * state->width;
                for (int x = 0; x < state->width; ++x) {
                    const auto* p = state->pixels + size_t(y) * state->stride + size_t(x) * 6;
                    dstRow[x] = {
                        float(uint16_t(p[0]) | uint16_t(p[1]) << 8) / maximum,
                        float(uint16_t(p[2]) | uint16_t(p[3]) << 8) / maximum,
                        float(uint16_t(p[4]) | uint16_t(p[5]) << 8) / maximum};
                }
                cmsDoTransform(state->transform.get(), dstRow, dstRow, state->width);
                if (!hdr) continue;
                for (int x = 0; x < state->width; ++x) {
                    const float sx = state->width > 1 ? float(x) * (state->mapWidth - 1) / (state->width - 1) : (state->mapWidth - 1) * 0.5f;
                    const float sy = state->height > 1 ? float(y) * (state->mapHeight - 1) / (state->height - 1) : (state->mapHeight - 1) * 0.5f;
                    const int x0 = int(sx), y0 = int(sy);
                    const int x1 = std::min(x0 + 1, state->mapWidth - 1);
                    const int y1 = std::min(y0 + 1, state->mapHeight - 1);
                    const float fx = sx - x0, fy = sy - y0;
                    auto interpolate = [&](int channel) {
                        const float a = sampleGain(x0, y0, channel), b = sampleGain(x1, y0, channel),
                                    c = sampleGain(x0, y1, channel), d = sampleGain(x1, y1, channel);
                        return (a + (b - a) * fx) * (1.0f - fy) + (c + (d - c) * fx) * fy;
                    };
                    const RGB p = dstRow[x];
                    if (state->file.iso) {
                        const auto res = state->toCanonical(ultrahdr::applyGainLUT(
                            state->toApplication({p.r, p.g, p.b}),
                            ultrahdr::Color{{{interpolate(0), interpolate(1), interpolate(2)}}},
                            *state->lookup, state->file.iso.get()));
                        if (!std::isfinite(res.r) || !std::isfinite(res.g) || !std::isfinite(res.b)) {
                            invalidPixels.store(true, std::memory_order_relaxed);
                        }
                        dstRow[x] = {res.r, res.g, res.b};
                    } else {
                        const float boost = 1.0f + (state->file.info.contentHeadroom - 1.0f) * interpolate(0);
                        if (!std::isfinite(p.r) || !std::isfinite(p.g) || !std::isfinite(p.b) || !std::isfinite(boost)) {
                            invalidPixels.store(true, std::memory_order_relaxed);
                        }
                        dstRow[x] = {p.r * boost, p.g * boost, p.b * boost};
                    }
                }
            }
        });
        if (invalidPixels.load()) invalid("HEIF contains nonfinite samples");
        if (hdr && first + count == uint32_t(state->height)) {
            state->map.reset();
            state->gain = nullptr;
        }
    };
    rows.finish = [state] {
        auto finishCb = std::move(state->onFinish);
        state->release();
        if (finishCb) finishCb();
    };
    return rows;
}
}
