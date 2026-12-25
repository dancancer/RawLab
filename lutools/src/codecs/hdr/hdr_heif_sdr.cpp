#include "codecs/hdr/hdr_heif.h"
#include "codecs/hdr/hdr_heif_internal.h"
#include "codecs/hdr/hdr_heif_color.h"
#include "base/parallel_pixels.h"
#include <libheif/heif_items.h>
#include <lcms2.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>

namespace sony2fuji::hdr {
using namespace heif;
namespace {
struct SDRSource {
    Context context{nullptr,heif_context_free};
    Handle primary{nullptr,heif_image_handle_release};
    std::vector<uint8_t> profile;
    int lumaBits=0;
    uint64_t pixels=0;
};

SDRSource openSDR(const void* data,size_t size,bool* gainMapBase,uint64_t maxPixels) {
    SDRSource source;
    source.context=contextFromMemory(data,size);
    const auto& context=source.context;
    heif_image_handle* primary=nullptr;
    checked(heif_context_get_primary_image_handle(context.get(),&primary));
    source.primary.reset(primary);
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
    const int width=heif_image_handle_get_ispe_width(primary);
    const int height=heif_image_handle_get_ispe_height(primary);
    source.lumaBits=lumaBits;
    source.pixels=uint64_t(std::max(width,0))*std::max(height,0);
    if (!source.pixels || source.pixels>maxPixels)
        invalid("HEIF exceeds source pixel budget");
    heif_color_profile_nclx* nclxCheck = nullptr;
    if (heif_image_handle_get_nclx_color_profile(primary, &nclxCheck).code == heif_error_Ok && nclxCheck) {
        const auto transfer = nclxCheck->transfer_characteristics;
        heif_nclx_color_profile_free(nclxCheck);
        if (transfer == heif_transfer_characteristic_ITU_R_BT_2100_0_PQ ||
            transfer == heif_transfer_characteristic_ITU_R_BT_2100_0_HLG) {
            unsupported(kHdrReasonUnsupportedColor, "HDR HEIF transfer requires HDR import");
        }
    }
    source.profile=heifRGBProfile(primary,true);
    const auto& profile=source.profile;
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
    return source;
}

// 返回是否输出 16 位。
bool admitSDR(const SDRSource& source,const std::optional<uint64_t>& reduceDepthAbove) {
    if (source.lumaBits==8) {
        admitMemory(source.pixels*32u);
        return false;
    }
    if (!reduceDepthAbove || source.pixels<=*reduceDepthAbove) {
        try {
            admitMemory(source.pixels*48u);
            return true;
        } catch (const Error& error) {
            if (!reduceDepthAbove || error.status!=RenderStatus::OutOfMemory) throw;
        }
    }
    // 10 位 4:2:2 旋转 90 度时先整幅展开成 4:4:4，实测峰值约每像素 18 字节。
    admitMemory(source.pixels*24u);
    return false;
}

struct Edges { int left=0, right=0, top=0, bottom=0; };

DecodedSDRImage decodeSource(const SDRSource& source,const std::optional<uint64_t>& reduceDepthAbove,const Edges& crop={}) {
    const auto& profile=source.profile;
    const bool highBit=source.lumaBits>8;
    const bool deepOutput=admitSDR(source,reduceDepthAbove);
    auto decoded=decode(source.primary.get(),false,0,highBit ? heif_chroma_interleaved_RRGGBB_LE : heif_chroma_interleaved_RGB,true);
    if (crop.left || crop.right || crop.top || crop.bottom)
        checked(heif_image_crop(decoded.get(),crop.left,crop.right,crop.top,crop.bottom));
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
    const size_t outPixelBytes=deepOutput ? 8u : 4u;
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
    result.bitsPerComponent=deepOutput ? 16 : 8;
    result.pixels.resize(static_cast<size_t>(outputPixels)*outPixelBytes);
    if (highBit) {
        const uint32_t maxSample=(1u<<sampleBits)-1u;
        parallelRowRanges(decodedHeight,decodedWidth,[&](int firstRow,int lastRow) {
            std::vector<uint16_t> rowRgb(size_t(decodedWidth)*3);
            std::vector<uint16_t> convertedRgb(transform ? size_t(decodedWidth)*3 : 0);
            for (int y=firstRow;y<lastRow;++y) {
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
                auto* dst=result.pixels.data()+size_t(y)*decodedWidth*outPixelBytes;
                if (!deepOutput) {
                    for (int x=0;x<decodedWidth;++x) {
                        for (int c=0;c<3;++c) dst[size_t(x)*4+c]=uint8_t((finalRgb[size_t(x)*3+c]*255u+32767u)/65535u);
                        dst[size_t(x)*4+3]=255;
                    }
                    continue;
                }
                for (int x=0;x<decodedWidth;++x) {
                    const uint16_t vals[4]={finalRgb[size_t(x)*3],finalRgb[size_t(x)*3+1],finalRgb[size_t(x)*3+2],65535u};
                    for (int c=0;c<4;++c) {
                        dst[size_t(x)*8+c*2]=uint8_t(vals[c]&0xFFu);
                        dst[size_t(x)*8+c*2+1]=uint8_t(vals[c]>>8);
                    }
                }
            }
        });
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

DecodedSDRImage decodeSDR(const void* data,size_t size,bool* gainMapBase=nullptr,const SDRHEIFLimits& limits={}) {
    return decodeSource(openSDR(data,size,gainMapBase,limits.maxPixels),limits.reduceDepthAbove);
}

struct Thumbnail { heif_item_id id; int width, height; };

// 自带的缩略图里长边不小于 longEdge 的，从小到大；宽高是存储方向的。
std::vector<Thumbnail> embeddedThumbnails(const heif_image_handle* primary,uint32_t longEdge) {
    std::array<heif_item_id,16> ids{};
    const int count=heif_image_handle_get_list_of_thumbnail_IDs(primary,ids.data(),int(ids.size()));
    std::vector<Thumbnail> result;
    for (int i=0;i<count;++i) {
        heif_image_handle* found=nullptr;
        if (heif_image_handle_get_thumbnail(primary,ids[i],&found).code!=heif_error_Ok) continue;
        const Handle handle(found,heif_image_handle_release);
        const Thumbnail item{ids[i],heif_image_handle_get_ispe_width(found),heif_image_handle_get_ispe_height(found)};
        if (item.width>0 && item.height>0 && std::max(item.width,item.height)>=int64_t(longEdge)) result.push_back(item);
    }
    std::sort(result.begin(),result.end(),[](const Thumbnail& a,const Thumbnail& b) {
        return std::max(a.width,a.height)<std::max(b.width,b.height);
    });
    return result;
}

SDRSource thumbnailSource(const heif_image_handle* primary,heif_item_id id) {
    SDRSource source;
    heif_image_handle* handle=nullptr;
    checked(heif_image_handle_get_thumbnail(primary,id,&handle));
    source.primary.reset(handle);
    source.lumaBits=heif_image_handle_get_luma_bits_per_pixel(handle);
    source.pixels=uint64_t(std::max(heif_image_handle_get_width(handle),0))*std::max(heif_image_handle_get_height(handle),0);
    if (!source.pixels || source.pixels>kMaxSourcePixels || (source.lumaBits!=8 && source.lumaBits!=10 && source.lumaBits!=12))
        invalid("Unsupported HEIF thumbnail");
    return source;
}

// 索尼相机把缩略图补齐到 64 的倍数，码流里却不写裁剪，libheif 因尺寸不符拒绝解码。
// 这里把容器里的尺寸改成补齐后的，解码后裁掉补在右边和下边的部分。
DecodedSDRImage decodePaddedThumbnail(std::vector<uint8_t>& bytes,const Thumbnail& item,const std::vector<uint8_t>& profile) {
    const auto box=[](int width,int height) {
        std::array<uint8_t,20> data{0,0,0,20,'i','s','p','e'};
        for (int i=0;i<4;++i) {
            data[12+i]=uint8_t(uint32_t(width)>>(24-8*i));
            data[16+i]=uint8_t(uint32_t(height)>>(24-8*i));
        }
        return data;
    };
    const int width=(item.width+63)/64*64, height=(item.height+63)/64*64;
    const auto stored=box(item.width,item.height), padded=box(width,height);
    const auto at=std::search(bytes.begin(),bytes.end(),stored.begin(),stored.end());
    if (at==bytes.end()) invalid("HEIF thumbnail has no size");
    std::copy(padded.begin(),padded.end(),at);
    const auto context=contextFromMemory(bytes.data(),bytes.size());
    std::copy(stored.begin(),stored.end(),at);
    heif_image_handle* primary=nullptr;
    checked(heif_context_get_primary_image_handle(context.get(),&primary));
    const Handle owner(primary,heif_image_handle_release);
    auto source=thumbnailSource(primary,item.id);
    source.profile=profile;
    const int right=width-item.width, bottom=height-item.height;
    Edges crop;
    switch (orientation(context.get(),source.primary.get())) {
        case 1: crop={0,right,0,bottom}; break;
        case 2: crop={right,0,0,bottom}; break;
        case 3: crop={right,0,bottom,0}; break;
        case 4: crop={0,right,bottom,0}; break;
        case 5: crop={0,bottom,0,right}; break;
        case 6: crop={bottom,0,0,right}; break;
        case 7: crop={bottom,0,right,0}; break;
        case 8: crop={0,bottom,right,0}; break;
        default: invalid("Invalid HEIF thumbnail orientation");
    }
    return decodeSource(source,0,crop);
}
}

DecodedSDRImage decodeSDRHEIFBytes(const void* data, size_t size) {
    if (!data || !size || size > 512ull * 1024 * 1024)
        throw Error(RenderStatus::IoError, kHdrReasonInputIo,
            kHdrFieldPath, "HEIF compressed input exceeds the file budget");
    admitMemory(static_cast<uint64_t>(size) * 2);
    return decodeSDR(data, size);
}
namespace {
std::vector<uint8_t> readSDRHEIFFile(const char* path) {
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
    return bytes;
}
}
DecodedSDRImage decodeSDRHEIFFile(const char* path, bool* gainMap, const SDRHEIFLimits& limits) {
    if (gainMap) *gainMap=false;
    const auto bytes=readSDRHEIFFile(path);
    return decodeSDR(bytes.data(),bytes.size(),gainMap,limits);
}
DecodedSDRImage decodeSDRHEIFThumbnail(const char* path, uint32_t longEdge, const SDRHEIFLimits& limits) {
    auto bytes=readSDRHEIFFile(path);
    bool gainMap=false;
    auto source=openSDR(bytes.data(),bytes.size(),&gainMap,limits.maxPixels);
    for (const auto& item : embeddedThumbnails(source.primary.get(),longEdge)) {
        try {
            auto thumbnail=thumbnailSource(source.primary.get(),item.id);
            thumbnail.profile=source.profile;
            return decodeSource(thumbnail,0);
        } catch (const Error&) {}
        try {
            return decodePaddedThumbnail(bytes,item,source.profile);
        } catch (const Error&) {
            // 相机还会附 JPEG 缩略图，这里没有对应的解码器，换下一张。
        }
    }
    // 整张解码要几百 MB，相册同时要多张缩略图时一张一张来。
    static std::mutex primaryDecode;
    const std::lock_guard<std::mutex> lock(primaryDecode);
    return decodeSource(source,0);
}
DecodedSDRImage inspectSDRHEIFFile(const char* path, const SDRHEIFLimits& limits) {
    const auto bytes=readSDRHEIFFile(path);
    const auto source=openSDR(bytes.data(),bytes.size(),nullptr,limits.maxPixels);
    DecodedSDRImage result;
    result.width=uint32_t(heif_image_handle_get_width(source.primary.get()));
    result.height=uint32_t(heif_image_handle_get_height(source.primary.get()));
    result.bitsPerComponent=uint8_t(source.lumaBits);
    return result;
}
}
