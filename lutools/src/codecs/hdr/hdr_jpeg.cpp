#include "codecs/hdr/hdr_jpeg.h"
#include "codecs/hdr/hdr_row_source.h"
#include "sony2fuji/pixel_limits.h"
#include "base/hdr_half.h"
#include "base/hdr_simd_ops.h"
#include "base/hdr_progress.h"
#include "base/hdr_resample.h"
#include "base/hdr_srgb_lut.h"
#include "base/parallel_pixels.h"
#include "base/processing_cancellation.h"
#include "codecs/hdr/hdr_image.h"
#include "codecs/hdr/hdr_metadata.h"
#include <ultrahdr_api.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <deque>
#include <memory>
#include <csetjmp>
#include <cstdlib>
#include <jpeglib.h>
#include <jerror.h>
#include <ultrahdr/gainmapmath.h>
#include <ultrahdr/jpegr.h>
#include <ultrahdr/jpegdecoderhelper.h>
#include <ultrahdr/icc.h>
#include <image_io/xml/xml_reader.h>
#include <image_io/xml/xml_handler.h>
#include <image_io/xml/xml_element_rules.h>
#include <cctype>
#include <cfloat>
#include <cstring>
#include <limits>
#include <locale>
#include <map>
#include <sstream>
#include <string>

namespace sony2fuji::hdr {
namespace {
using Decoder=std::unique_ptr<uhdr_codec_private_t,decltype(&uhdr_release_decoder)>;
using Encoder=std::unique_ptr<uhdr_codec_private_t,decltype(&uhdr_release_encoder)>;
void checked(uhdr_error_info_t result) {
    if (result.error_code!=UHDR_CODEC_OK)
        throw Error(result.error_code==UHDR_CODEC_MEM_ERROR ? RenderStatus::OutOfMemory : RenderStatus::ProcessingError,
            result.error_code==UHDR_CODEC_MEM_ERROR ? kHdrReasonOutOfMemory : kHdrReasonMalformedAux,
            kHdrFieldSource, result.has_detail ? result.detail : "Ultra HDR codec rejected the image");
}
uhdr_compressed_image_t compressed(const void* bytes,size_t size) {
    uhdr_compressed_image_t image{};
    image.data=const_cast<void*>(bytes); image.data_sz=image.capacity=size;
    image.cg=UHDR_CG_UNSPECIFIED; image.ct=UHDR_CT_UNSPECIFIED; image.range=UHDR_CR_UNSPECIFIED;
    return image;
}
Decoder decoder(const void* bytes,size_t size,bool linear) {
    Decoder result(uhdr_create_decoder(),uhdr_release_decoder);
    if (!result) throw std::bad_alloc();
    auto image=compressed(bytes,size); checked(uhdr_dec_set_image(result.get(),&image));
    if (linear) {
        checked(uhdr_dec_set_out_color_transfer(result.get(),UHDR_CT_LINEAR));
        checked(uhdr_dec_set_out_img_format(result.get(),UHDR_IMG_FMT_64bppRGBAHalfFloat));
    }
    checked(uhdr_dec_probe(result.get())); return result;
}
struct JPEGView { const void* data;size_t data_sz; };
struct JPEGParts { std::vector<uint8_t> base,gain;unsigned gainComponents; };
JPEGParts jpegParts(const void* data,size_t size) {
    auto input=compressed(data,size);ultrahdr::JpegR reader(nullptr);
    ultrahdr::jpeg_info_struct base,gain;ultrahdr::jpegr_info_struct info{};
    info.primaryImgInfo=&base;info.gainmapImgInfo=&gain;
    checked(reader.getJPEGRInfo(&input,&info));
    return {std::move(base.imgData),std::move(gain.imgData),gain.numComponents};
}
RGB toSRGB(RGB p,uhdr_color_gamut_t gamut) {
    if (gamut==UHDR_CG_BT_709) return p;
    if (gamut==UHDR_CG_DISPLAY_P3) return {
        1.2247453f*p.r-.2249044f*p.g-.0000000f*p.b,
        -.0420581f*p.r+1.0420810f*p.g+.0000000f*p.b,
        -.0196423f*p.r-.0786549f*p.g+1.0985372f*p.b};
    if (gamut==UHDR_CG_BT_2100) return {
        1.6604910f*p.r-.5876411f*p.g-.0728499f*p.b,
        -.1245505f*p.r+1.1328999f*p.g-.0083494f*p.b,
        -.0181508f*p.r-.1005789f*p.g+1.1187297f*p.b};
    throw Error(RenderStatus::Unsupported, kHdrReasonUnsupportedColor, kHdrFieldSource,
        "Unknown Ultra HDR output gamut");
}
std::vector<uint8_t> stream(uhdr_codec_private_t* enc) {
    checked(uhdr_encode(enc)); const auto* data=uhdr_get_encoded_stream(enc);
    if (!data || !data->data || !data->data_sz) throw std::runtime_error("Empty Ultra HDR output");
    const auto* bytes=static_cast<const uint8_t*>(data->data);
    return {bytes,bytes+data->data_sz};
}

void validateDualMetadata(const void* bytes,size_t size,const uhdr_gainmap_metadata_t& iso) {
    using namespace photos_editing_formats::image_io;
    const std::string isoName="urn:iso:std:iso:ts:21496:-1",xmpName="http://ns.adobe.com/hdr-gain-map/1.0/";
    const auto* begin=static_cast<const uint8_t*>(bytes); const auto* end=begin+size;
    if (std::search(begin,end,isoName.begin(),isoName.end())==end ||
        std::search(begin,end,xmpName.begin(),xmpName.end())==end) return;
    auto bad=[]() {
        throw Error(RenderStatus::ProcessingError, kHdrReasonMalformedAux,
            kHdrFieldSource, "Conflicting ISO and XMP gain-map descriptions");
    };
    const auto parts=jpegParts(bytes,size);
    ultrahdr::JpegDecoderHelper parser;
    checked(parser.parseImage(parts.gain.data(),parts.gain.size()));
    const auto* xmpBytes=static_cast<const uint8_t*>(parser.getXMPPtr());
    size_t xmpSize=parser.getXMPSize();
    const char prefix[]="http://ns.adobe.com/xap/1.0/";
    if (!xmpBytes || xmpSize<sizeof(prefix) || std::memcmp(xmpBytes,prefix,sizeof(prefix))!=0) return;
    xmpBytes+=sizeof(prefix); xmpSize-=sizeof(prefix);
    if (!xmpSize || std::search(xmpBytes,xmpBytes+xmpSize,xmpName.begin(),xmpName.end())==xmpBytes+xmpSize) return;
    if (xmpSize>1024*1024) bad();

    struct Handler : XmlHandler {
        struct Frame {
            std::string name,attribute,text;
            std::map<std::string,std::string> namespaces,attributes;
            std::vector<std::string> seqItems;
            bool children=false,hasSeq=false;
        };
        std::vector<Frame> frames;
        std::map<std::string,std::vector<std::string>> fields;
        bool invalidXml=false;
        static std::string token(const XmlTokenContext& c) { std::string v; c.BuildTokenValue(&v); return v; }
        static bool resolveNs(const Frame& f,const std::string& qname,bool isAttr,std::string& uri,std::string& local) {
            const auto colon=qname.find(':');
            if (colon==std::string::npos && isAttr) return false;
            const auto pfx=colon==std::string::npos ? std::string{} : qname.substr(0,colon);
            local=colon==std::string::npos ? qname : qname.substr(colon+1);
            const auto it=f.namespaces.find(pfx);
            if (it==f.namespaces.end()) return false;
            uri=it->second; return true;
        }
        DataMatchResult StartElement(const XmlTokenContext& c) override {
            if (frames.size()>=64) { invalidXml=true; return c.GetResult(); }
            Frame next; next.name=token(c);
            if (!frames.empty()) { next.namespaces=frames.back().namespaces; frames.back().children=true; }
            frames.push_back(std::move(next)); return c.GetResult();
        }
        DataMatchResult AttributeName(const XmlTokenContext& c) override {
            if (frames.empty()) { invalidXml=true; return c.GetResult(); }
            frames.back().attribute=token(c); return c.GetResult();
        }
        DataMatchResult AttributeValue(const XmlTokenContext& c) override {
            if (frames.empty()) { invalidXml=true; return c.GetResult(); }
            auto& f=frames.back(); auto v=token(c);
            if (v.size()<2) { invalidXml=true; return c.GetResult(); }
            v=v.substr(1,v.size()-2);
            if (!f.attributes.emplace(f.attribute,v).second || f.attributes.size()>64) invalidXml=true;
            if (f.attribute=="xmlns") f.namespaces[""]=v;
            else if (f.attribute.rfind("xmlns:",0)==0) f.namespaces[f.attribute.substr(6)]=v;
            return c.GetResult();
        }
        DataMatchResult ElementContent(const XmlTokenContext& c) override {
            if (!frames.empty()) frames.back().text+=token(c);
            return c.GetResult();
        }
        DataMatchResult FinishElement(const XmlTokenContext& c) override {
            if (frames.empty()) { invalidXml=true; return c.GetResult(); }
            const auto frame=std::move(frames.back()); frames.pop_back();
            const auto endName=token(c);
            if (!endName.empty() && endName!=frame.name) { invalidXml=true; return c.GetResult(); }
            std::string uri,local;
            for (const auto& [aname,aval]:frame.attributes) {
                if (resolveNs(frame,aname,true,uri,local) && uri=="http://ns.adobe.com/hdr-gain-map/1.0/") {
                    if (!fields.emplace(local,std::vector<std::string>{aval}).second) invalidXml=true;
                }
            }
            if (resolveNs(frame,frame.name,false,uri,local)) {
                if (uri=="http://www.w3.org/1999/02/22-rdf-syntax-ns#") {
                    if (local=="li" && !frame.children && !frames.empty()) frames.back().seqItems.push_back(frame.text);
                    else if (local=="Seq" && !frames.empty()) { frames.back().seqItems=frame.seqItems; frames.back().hasSeq=true; }
                } else if (uri=="http://ns.adobe.com/hdr-gain-map/1.0/") {
                    if (frame.hasSeq) {
                        if (!fields.emplace(local,frame.seqItems).second) invalidXml=true;
                    } else if (!frame.children) {
                        if (!fields.emplace(local,std::vector<std::string>{frame.text}).second) invalidXml=true;
                    }
                }
            }
            return c.GetResult();
        }
    } handler;

    std::string xml(reinterpret_cast<const char*>(xmpBytes),xmpSize);
    size_t start=0,limit=xml.size();
    while (start<limit && (xml[start]=='\0' || std::isspace(static_cast<unsigned char>(xml[start])))) ++start;
    while (start+2<=limit && xml.compare(start,2,"<?")==0) {
        const auto close=xml.find("?>",start+2); if (close==std::string::npos) bad(); start=close+2;
        while (start<limit && std::isspace(static_cast<unsigned char>(xml[start]))) ++start;
    }
    while (limit>start && (xml[limit-1]=='\0' || std::isspace(static_cast<unsigned char>(xml[limit-1])))) --limit;
    while (limit>=start+2 && xml.compare(limit-2,2,"?>")==0) {
        const auto open=xml.rfind("<?",limit-2); if (open==std::string::npos || open<start) bad(); limit=open;
        while (limit>start && std::isspace(static_cast<unsigned char>(xml[limit-1]))) --limit;
    }
    if (start>=limit) bad();
    MessageHandler messages; XmlReader reader(&handler,&messages);
    reader.StartParse(std::make_unique<XmlElementRule>());
    reader.Parse(xml.substr(start,limit-start));
    reader.FinishParse();
    if (reader.HasErrors() || handler.invalidXml || !handler.frames.empty()) bad();
    if (handler.fields.empty()) return;

    auto parseNumber=[&](const std::string& text) {
        std::istringstream in(text); in.imbue(std::locale::classic()); double v=0;
        if (!(in>>v) || !(in>>std::ws).eof() || !std::isfinite(v)) bad();
        return v;
    };
    auto toLinear=[&](double v,bool log2Scale) {
        const double out=log2Scale ? std::exp2(v) : v;
        if (!std::isfinite(out) || out>std::numeric_limits<float>::max()) bad();
        return float(out);
    };
    const auto verIt=handler.fields.find("Version");
    if (verIt==handler.fields.end() || verIt->second.size()!=1 || parseNumber(verIt->second[0])!=1.0) bad();
    if (!handler.fields.count("HDRCapacityMax") && !handler.fields.count("GainMapMax")) return;
    if (!handler.fields.count("HDRCapacityMax") || !handler.fields.count("GainMapMax")) bad();
    if (const auto baseIt=handler.fields.find("BaseRenditionIsHDR"); baseIt!=handler.fields.end()) {
        if (baseIt->second.size()!=1 || (baseIt->second[0]!="False" && baseIt->second[0]!="false" && baseIt->second[0]!="0")) bad();
    }

    auto same=[](float a,float b) {
        return std::isfinite(a) && std::isfinite(b) && std::abs(a-b)<=5e-4f*std::max({1.0f,std::abs(a),std::abs(b)});
    };
    auto scalarField=[&](const char* key,bool required,double defRaw,bool log2Scale) {
        const auto it=handler.fields.find(key);
        if (it==handler.fields.end()) { if (required) bad(); return toLinear(defRaw,log2Scale); }
        if (it->second.size()!=1) bad();
        return toLinear(parseNumber(it->second[0]),log2Scale);
    };
    // 支持 Adobe 标量属性与 <rdf:Seq><rdf:li> 三通道元素两种合法写法；
    // libultrahdr 编码 RGB 增益图时 XMP 只写第 0 通道标量，单值写法只核对第 0 通道，
    // 且 XMP 1.0 不含 use_base_cg 字段，不拿固定默认值反否 ISO 的 alternate gamut。
    auto checkChannels=[&](const char* key,bool required,double defRaw,bool log2Scale,const float isoVals[3],bool positive,bool nonNegative) {
        const auto it=handler.fields.find(key);
        if (it==handler.fields.end()) {
            if (required) bad();
            const float v=toLinear(defRaw,log2Scale);
            if (!same(v,isoVals[0])) bad();
            return;
        }
        if (it->second.size()!=1 && it->second.size()!=3) bad();
        for (size_t i=0;i<it->second.size();++i) {
            const float v=toLinear(parseNumber(it->second[i]),log2Scale);
            if ((positive && v<=0) || (nonNegative && v<0) || !same(v,isoVals[i])) bad();
        }
    };
    const float capMin=scalarField("HDRCapacityMin",false,0.0,true);
    const float capMax=scalarField("HDRCapacityMax",true,0.0,true);
    if (!same(capMin,iso.hdr_capacity_min) || !same(capMax,iso.hdr_capacity_max)) bad();
    checkChannels("GainMapMin",false,0.0,true,iso.min_content_boost,true,false);
    checkChannels("GainMapMax",true,0.0,true,iso.max_content_boost,true,false);
    checkChannels("Gamma",false,1.0,false,iso.gamma,true,false);
    checkChannels("OffsetSDR",false,1.0/64.0,false,iso.offset_sdr,false,true);
    checkChannels("OffsetHDR",false,1.0/64.0,false,iso.offset_hdr,false,true);
}
struct JPEGError { jpeg_error_mgr manager{}; std::jmp_buf jump; };
struct ScaledJPEG {
    uhdr_raw_image_t image{};
    std::array<std::vector<uint8_t>,3> planes;
};
ScaledJPEG scaledJPEG(const void* bytes,size_t size,uint32_t longEdge,bool rawYUV) {
    struct State {
        jpeg_decompress_struct codec{}; JPEGError error;
        ScaledJPEG output;
        ~State() { jpeg_destroy_decompress(&codec); }
    };
    auto state=std::make_unique<State>(); auto& c=state->codec;
    c.err=jpeg_std_error(&state->error.manager);
    state->error.manager.error_exit=[](j_common_ptr p) { std::longjmp(reinterpret_cast<JPEGError*>(p->err)->jump,1); };
    if (setjmp(state->error.jump)) throw std::runtime_error("Cannot decode scaled JPEG planes");
    jpeg_create_decompress(&c); jpeg_mem_src(&c,static_cast<const unsigned char*>(bytes),size);
    jpeg_read_header(&c,TRUE);
    if (!c.image_width || !c.image_height || uint64_t(c.image_width)*c.image_height>kMaxSourcePixels)
        throw std::invalid_argument("JPEG dimensions exceed source budget");
    if (longEdge && std::max(c.image_width,c.image_height)>longEdge) {
        c.scale_num=std::min(8u,std::max(1u,uint32_t(std::ceil(double(longEdge)*8/std::max(c.image_width,c.image_height)))));
        c.scale_denom=8;
    }
    const bool yuv=rawYUV && c.jpeg_color_space==JCS_YCbCr;
    c.out_color_space=yuv ? JCS_YCbCr : c.num_components==1 ? JCS_GRAYSCALE : JCS_RGB;
    c.raw_data_out=yuv; c.dct_method=JDCT_ISLOW;
    jpeg_calc_output_dimensions(&c);
    // Progressive/multi-scan JPEG 先保留原尺寸 DCT 系数，即使输出已缩小。
    const uint64_t coefficients=jpeg_has_multiple_scans(&c) ? uint64_t(c.image_width)*c.image_height*c.num_components*2+262144 : 0;
    admitMemory(uint64_t(c.output_width)*c.output_height*24+coefficients);
    jpeg_start_decompress(&c);
    auto& output=state->output; auto& image=output.image;
    image.w=c.output_width; image.h=c.output_height; image.ct=UHDR_CT_SRGB; image.range=UHDR_CR_FULL_RANGE;
    if (yuv) {
        const unsigned cw=c.comp_info[1].downsampled_width,ch=c.comp_info[1].downsampled_height;
        const std::array<std::array<unsigned,3>,6> formats={{{1,1,UHDR_IMG_FMT_24bppYCbCr444},{2,1,UHDR_IMG_FMT_16bppYCbCr422},
            {2,2,UHDR_IMG_FMT_12bppYCbCr420},{1,2,UHDR_IMG_FMT_16bppYCbCr440},
            {4,1,UHDR_IMG_FMT_12bppYCbCr411},{4,2,UHDR_IMG_FMT_10bppYCbCr410}}};
        image.fmt=UHDR_IMG_FMT_UNSPECIFIED;
        for (const auto& f:formats) if ((image.w+f[0]-1)/f[0]==cw && (image.h+f[1]-1)/f[1]==ch)
            image.fmt=static_cast<uhdr_img_fmt_t>(f[2]);
        if (image.fmt==UHDR_IMG_FMT_UNSPECIFIED || c.num_components!=3) throw std::runtime_error("Unsupported scaled JPEG subsampling");
        std::array<unsigned,3> blockRows{};
        for (int i=0;i<3;++i) {
            const auto& component=c.comp_info[i];
#if JPEG_LIB_VERSION >= 70
            image.stride[i]=component.width_in_blocks*component.DCT_h_scaled_size;
            blockRows[i]=component.v_samp_factor*component.DCT_v_scaled_size;
#else
            image.stride[i]=component.width_in_blocks*component.DCT_scaled_size;
            blockRows[i]=component.v_samp_factor*component.DCT_scaled_size;
#endif
            if (blockRows[i]>32) throw std::runtime_error("Invalid JPEG MCU rows");
            output.planes[i].resize(size_t(image.stride[i])*blockRows[i]*c.total_iMCU_rows);
            image.planes[i]=output.planes[i].data();
        }
        unsigned block=0;
        while (c.output_scanline<c.output_height) {
            JSAMPROW rows[3][32]{}; JSAMPARRAY planes[]={rows[0],rows[1],rows[2]};
            for (int i=0;i<3;++i) for (unsigned y=0;y<blockRows[i];++y)
                rows[i][y]=output.planes[i].data()+size_t(block*blockRows[i]+y)*image.stride[i];
#if JPEG_LIB_VERSION >= 70
            const unsigned lines=c.max_v_samp_factor*c.min_DCT_v_scaled_size;
#else
            const unsigned lines=c.max_v_samp_factor*c.min_DCT_scaled_size;
#endif
            if (!jpeg_read_raw_data(&c,planes,lines)) throw std::runtime_error("Truncated JPEG planes");
            ++block;
        }
    } else {
        image.fmt=c.output_components==1 ? UHDR_IMG_FMT_8bppYCbCr400 : UHDR_IMG_FMT_24bppRGB888;
        image.stride[0]=image.w;
        const size_t row=size_t(image.w)*c.output_components;
        output.planes[0].resize(row*image.h); image.planes[0]=output.planes[0].data();
        while (c.output_scanline<c.output_height) {
            JSAMPROW line=output.planes[0].data()+size_t(c.output_scanline)*row;
            if (!jpeg_read_scanlines(&c,&line,1)) throw std::runtime_error("Truncated JPEG scanline");
        }
    }
    jpeg_finish_decompress(&c); return std::move(output);
}
std::pair<uint32_t,uint32_t> targetSize(int width,int height,uint32_t edge) {
    const double scale=edge && uint32_t(std::max(width,height))>edge ? double(edge)/std::max(width,height) : 1;
    return {std::max(1u,uint32_t(std::lround(width*scale))),std::max(1u,uint32_t(std::lround(height*scale)))};
}
ImageData expandJPEGPlanes(JPEGView base,JPEGView map,
    const void* icc,size_t iccSize,uhdr_gainmap_metadata_t description,uint32_t nativeWidth,uint32_t nativeHeight,uint32_t longEdge,uhdr_color_gamut_t declaredGamut=UHDR_CG_UNSPECIFIED) {
    auto sdr=scaledJPEG(base.data,base.data_sz,longEdge,true);
    auto gain=scaledJPEG(map.data,map.data_sz,longEdge,false);
    sdr.image.cg=iccSize ? ultrahdr::IccHelper::readIccColorGamut(const_cast<void*>(icc),iccSize) : declaredGamut;
    ultrahdr::JpegDecoderHelper parser; checked(parser.parseImage(map.data,map.data_sz));
    gain.image.cg=!description.use_base_cg && parser.getICCSize() ? ultrahdr::IccHelper::readIccColorGamut(const_cast<void*>(static_cast<const void*>(parser.getICCPtr())),parser.getICCSize()) : sdr.image.cg;
    if (sdr.image.cg==UHDR_CG_UNSPECIFIED || gain.image.cg==UHDR_CG_UNSPECIFIED || (!description.use_base_cg && !parser.getICCSize()))
        throw Error(RenderStatus::Unsupported, kHdrReasonUnsupportedColor, kHdrFieldSource, "Missing gain-map application gamut");
    ultrahdr::uhdr_gainmap_metadata_ext_t metadata(description,"1.0");
    ultrahdr::uhdr_raw_image_ext_t output(UHDR_IMG_FMT_64bppRGBAHalfFloat,UHDR_CG_UNSPECIFIED,
        UHDR_CT_LINEAR,UHDR_CR_FULL_RANGE,sdr.image.w,sdr.image.h,64);
    ultrahdr::JpegR processor(nullptr);
    checked(processor.applyGainMap(&sdr.image,&gain.image,&metadata,UHDR_CT_LINEAR,UHDR_IMG_FMT_64bppRGBAHalfFloat,FLT_MAX,&output));
    ImageData linear(output.w,output.h); const auto* pixels=static_cast<const uint16_t*>(output.planes[0]);
    for (unsigned y=0;y<output.h;++y) for (unsigned x=0;x<output.w;++x) {
        const auto* p=pixels+(size_t(y)*output.stride[0]+x)*4;
        linear.at(x,y)=toSRGB({halfToFloat(p[0]),halfToFloat(p[1]),halfToFloat(p[2])},output.cg);
    }
    const auto [width,height]=targetSize(nativeWidth,nativeHeight,longEdge);
    return width==uint32_t(linear.width) && height==uint32_t(linear.height) ? std::move(linear) : resample(linear,width,height);
}
} // namespace

JPEGInfo probeJPEG(const void* data,size_t size) {
    auto dec=decoder(data,size,false);
    const int width=uhdr_dec_get_image_width(dec.get()),height=uhdr_dec_get_image_height(dec.get());
    const int mapWidth=uhdr_dec_get_gainmap_width(dec.get()),mapHeight=uhdr_dec_get_gainmap_height(dec.get());
    auto* metadata=uhdr_dec_get_gainmap_metadata(dec.get());
    if (width<=0 || height<=0 || uint64_t(width)*height>kMaxSourcePixels ||
        mapWidth<=0 || mapHeight<=0 || uint64_t(mapWidth)*mapHeight>kMaxSourcePixels || !metadata ||
        !std::isfinite(metadata->hdr_capacity_max) || metadata->hdr_capacity_max<1)
        throw Error(RenderStatus::ProcessingError, kHdrReasonMalformedAux, kHdrFieldSource,
            "Invalid Ultra HDR dimensions or headroom");
    validateDualMetadata(data,size,*metadata);
    return {uint32_t(width),uint32_t(height),0,std::max({1.0f,metadata->max_content_boost[0],metadata->max_content_boost[1],metadata->max_content_boost[2]})};
}

JPEGInfo probeAppleJPEG(const void* data,size_t size) {
    const auto parts=jpegParts(data,size);
    if(parts.gainComponents!=1)throw Error(RenderStatus::ProcessingError, kHdrReasonMalformedAux,
        kHdrFieldSource, "Apple JPEG gain map must be monochrome");
    ultrahdr::JpegDecoderHelper base,map;
    checked(base.parseImage(parts.base.data(),parts.base.size()));checked(map.parseImage(parts.gain.data(),parts.gain.size()));
    const auto width=base.getDecompressedImageWidth(),height=base.getDecompressedImageHeight();
    const auto mapWidth=map.getDecompressedImageWidth(),mapHeight=map.getDecompressedImageHeight();
    if (!width || !height || uint64_t(width)*height>kMaxSourcePixels || !mapWidth || !mapHeight || uint64_t(mapWidth)*mapHeight>kMaxSourcePixels)
        throw std::invalid_argument("Apple JPEG dimensions exceed source budget");
    return {width,height,0,0};
}
std::vector<uint8_t> jpegGainMapXMP(const void* data,size_t size) {
    const auto parts=jpegParts(data,size);
    ultrahdr::JpegDecoderHelper parser;checked(parser.parseImage(parts.gain.data(),parts.gain.size()));
    const auto* bytes=static_cast<const uint8_t*>(parser.getXMPPtr());size_t count=parser.getXMPSize();
    const char prefix[]="http://ns.adobe.com/xap/1.0/";
    if(bytes && count>=sizeof(prefix) && !std::memcmp(bytes,prefix,sizeof(prefix))) {bytes+=sizeof(prefix);count-=sizeof(prefix);}
    if(!bytes || !count)throw std::runtime_error("Missing Apple JPEG XMP");return {bytes,bytes+count};
}

ImageData decodeAppleJPEG(const void* data,size_t size,float headroom,uint32_t longEdge,const AppleGainMapMetadata& description,uint32_t declaredColor) {
    const auto parts=jpegParts(data,size);
    if(parts.gainComponents!=1 || !std::isfinite(headroom) || headroom<1)throw std::invalid_argument("Invalid Apple JPEG gain map");
    if(description.logarithmic) {
        ultrahdr::JpegDecoderHelper base;checked(base.parseImage(parts.base.data(),parts.base.size()));
        uhdr_gainmap_metadata_t metadata{};metadata.hdr_capacity_min=1;metadata.hdr_capacity_max=headroom;metadata.use_base_cg=1;
        for(int c=0;c<3;++c) {
            metadata.min_content_boost[c]=description.minBoost;metadata.max_content_boost[c]=description.maxBoost;
            metadata.gamma[c]=description.gamma;metadata.offset_sdr[c]=description.offsetSDR;metadata.offset_hdr[c]=description.offsetHDR;
        }
        return expandJPEGPlanes({parts.base.data(),parts.base.size()},{parts.gain.data(),parts.gain.size()},base.getICCPtr(),base.getICCSize(),metadata,
            base.getDecompressedImageWidth(),base.getDecompressedImageHeight(),longEdge,
            declaredColor==kHdrColorSrgb ? UHDR_CG_BT_709 : UHDR_CG_UNSPECIFIED);
    }
    auto encoded=scaledJPEG(parts.gain.data(),parts.gain.size(),longEdge,false);
    if(encoded.image.fmt!=UHDR_IMG_FMT_8bppYCbCr400)throw std::runtime_error("Apple JPEG gain map must be monochrome");
    ImageData gains(encoded.image.w,encoded.image.h);const auto* bytes=static_cast<const uint8_t*>(encoded.image.planes[0]);
    std::array<float,256> inverse709{};
    for(size_t i=0;i<inverse709.size();++i){const float v=float(i)/255;inverse709[i]=v<.081f ? v/4.5f : std::pow((v+.099f)/1.099f,1/.45f);}
    parallelRowRanges(int(encoded.image.h), int(encoded.image.w), [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            for (unsigned x = 0; x < encoded.image.w; ++x) {
                const float linear = inverse709[bytes[size_t(y) * encoded.image.stride[0] + x]];
                gains.at(int(x), y) = {linear, linear, linear};
            }
        }
    });
    auto output = decodeSDRJPEG(data, size, longEdge, declaredColor);
    if (gains.width != output.width || gains.height != output.height) gains = resample(gains, output.width, output.height);
    parallelPixelRanges(output.pixels.size(), [&](size_t first, size_t last) {
        for (size_t i = first; i < last; ++i) {
            const float boost = 1 + (headroom - 1) * gains.pixels[i].r;
            auto& p = output.pixels[i];
            p = {p.r * boost, p.g * boost, p.b * boost};
        }
    });
    return output;
}

ImageData decodeJPEG(const void* data,size_t size,uint32_t longEdge) {
    auto dec=decoder(data,size,true);
    const int w=uhdr_dec_get_image_width(dec.get()),h=uhdr_dec_get_image_height(dec.get());
    if (w<=0 || h<=0 || uint64_t(w)*h>kMaxSourcePixels) throw std::invalid_argument("Ultra HDR dimensions exceed source budget");
    const int gainWidth=uhdr_dec_get_gainmap_width(dec.get()),gainHeight=uhdr_dec_get_gainmap_height(dec.get());
    if (gainWidth<=0 || gainHeight<=0 || uint64_t(gainWidth)*gainHeight>kMaxSourcePixels)
        throw std::invalid_argument("Ultra HDR gain map exceeds source budget");
    // 上游 FINAL 路径完整解码底图与 gain map；辅助图可以大于底图。
    admitMemory(uint64_t(w)*h*48+uint64_t(gainWidth)*gainHeight*24);
    if (longEdge && uint32_t(std::max(w,h))>longEdge) {
        const double scale=double(longEdge)/std::max(w,h);
        checked(uhdr_add_effect_resize(dec.get(),std::max(1,int(std::lround(w*scale))),std::max(1,int(std::lround(h*scale)))));
    }
    checked(uhdr_decode(dec.get())); const auto* image=uhdr_get_decoded_image(dec.get());
    if (!image || !image->planes[0] || image->fmt!=UHDR_IMG_FMT_64bppRGBAHalfFloat || image->stride[0]<image->w)
        throw std::runtime_error("Invalid Ultra HDR decoded storage");
    ImageData output(image->w,image->h);
    const auto* pixels=static_cast<const uint16_t*>(image->planes[0]);
    parallelRowRanges(int(image->h), int(image->w), [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            for (unsigned x = 0; x < image->w; ++x) {
                const auto* p = pixels + (size_t(y) * image->stride[0] + x) * 4;
                output.at(int(x), y) = toSRGB({halfToFloat(p[0]), halfToFloat(p[1]), halfToFloat(p[2])}, image->cg);
            }
        }
    });
    return output;
}

ImageData decodeSDRJPEG(const void* data,size_t size,uint32_t longEdge,uint32_t declaredColor) {
    const auto parts=jpegParts(data,size);
    ultrahdr::JpegDecoderHelper parser;checked(parser.parseImage(parts.base.data(),parts.base.size()));
    const auto w=parser.getDecompressedImageWidth(),h=parser.getDecompressedImageHeight();
    if (!w || !h || uint64_t(w)*h>kMaxSourcePixels) throw std::invalid_argument("Ultra HDR dimensions exceed source budget");
    if (!parser.getICCSize() && declaredColor!=kHdrColorSrgb) throw std::runtime_error("Missing HDR JPEG RGB profile");
    auto scaled=scaledJPEG(parts.base.data(),parts.base.size(),longEdge,false);const auto* image=&scaled.image;
    const auto gamut=parser.getICCSize() ? ultrahdr::IccHelper::readIccColorGamut(parser.getICCPtr(),parser.getICCSize()) : UHDR_CG_BT_709;
    if (image->fmt!=UHDR_IMG_FMT_24bppRGB888) throw std::runtime_error("HDR JPEG base must be RGB");
    std::array<float,256> linear{};
    for(size_t i=0;i<linear.size();++i){const float v=float(i)/255;linear[i]=v<=.04045f ? v/12.92f : std::pow((v+.055f)/1.055f,2.4f);}
    ImageData output(image->w,image->h);
    const auto* pixels=static_cast<const uint8_t*>(image->planes[0]);
    parallelRowRanges(int(image->h), int(image->w), [&](int firstRow, int lastRow) {
        for (int y = firstRow; y < lastRow; ++y) {
            for (unsigned x = 0; x < image->w; ++x) {
                const auto* p = pixels + (size_t(y) * image->stride[0] + x) * 3;
                output.at(int(x), y) = toSRGB({linear[p[0]], linear[p[1]], linear[p[2]]}, gamut);
            }
        }
    });
    const auto [width,height]=targetSize(w,h,longEdge);
    return width==uint32_t(output.width) && height==uint32_t(output.height) ? std::move(output) : resample(output,width,height);
}

ImageData decodeJPEGPreview(const void* data,size_t size,uint32_t longEdge) {
    auto dec=decoder(data,size,false);
    const auto* base=uhdr_dec_get_base_image(dec.get()); const auto* map=uhdr_dec_get_gainmap_image(dec.get());
    const auto* icc=uhdr_dec_get_icc(dec.get()); auto* description=uhdr_dec_get_gainmap_metadata(dec.get());
    if (!base || !map || !icc || !description) throw std::runtime_error("Incomplete HDR JPEG planes");
    return expandJPEGPlanes({base->data,base->data_sz},{map->data,map->data_sz},icc->data,icc->data_sz,*description,
        uhdr_dec_get_image_width(dec.get()),uhdr_dec_get_image_height(dec.get()),longEdge);
}

std::vector<uint8_t> encodeSDRJPEG(const ImageData& image,uint32_t quality) {
    return encodeSDRJPEGRows(image.width, image.height, quality,
        [&](uint32_t y) { return image.pixels.data() + size_t(y) * image.width; });
}

std::vector<uint8_t> encodeSDRJPEGRows(uint32_t width, uint32_t height, uint32_t quality, const JPEGRowReader& read) {
    if (!width || !height || width>kMaxJpegSide || height>kMaxJpegSide || quality<1 || quality>100 || !read)
        throw std::invalid_argument("Invalid SDR JPEG dimensions or quality");
    // Keep the current buffer owned by C++ even if encoding exits before jpeg_finish_compress.
    struct Destination : jpeg_destination_mgr {
        std::vector<uint8_t> bytes = std::vector<uint8_t>(4096);

        static void init(j_compress_ptr codec) {
            auto& dest = *static_cast<Destination*>(codec->dest);
            dest.next_output_byte = dest.bytes.data();
            dest.free_in_buffer = dest.bytes.size();
        }

        static boolean grow(j_compress_ptr codec) {
            auto& dest = *static_cast<Destination*>(codec->dest);
            const auto size = dest.bytes.size();
            bool grown = false;
            if (size <= dest.bytes.max_size() / 2) {
                try {
                    dest.bytes.resize(size * 2);
                    grown = true;
                } catch (const std::bad_alloc&) {}
            }
            // Use libjpeg's error handler after leaving the C++ catch block.
            if (!grown) ERREXIT1(codec, JERR_OUT_OF_MEMORY, 10);
            dest.next_output_byte = dest.bytes.data() + size;
            dest.free_in_buffer = size;
            return TRUE;
        }

        static void finish(j_compress_ptr codec) {
            auto& dest = *static_cast<Destination*>(codec->dest);
            dest.bytes.resize(dest.bytes.size() - dest.free_in_buffer);
        }
    };
    struct State {
        jpeg_compress_struct codec{}; JPEGError error;
        Destination destination{};
        std::vector<uint8_t> row;
        ~State() { jpeg_destroy_compress(&codec); }
    };
    auto state=std::make_unique<State>(); state->row.resize(size_t(width)*3);
    state->codec.err=jpeg_std_error(&state->error.manager);
    state->error.manager.error_exit=[](j_common_ptr codec) { std::longjmp(reinterpret_cast<JPEGError*>(codec->err)->jump,1); };
    if (setjmp(state->error.jump)) throw std::runtime_error("SDR JPEG encoding failed");
    jpeg_create_compress(&state->codec);
    state->destination.init_destination = Destination::init;
    state->destination.empty_output_buffer = Destination::grow;
    state->destination.term_destination = Destination::finish;
    state->codec.dest = &state->destination;
    state->codec.image_width=width; state->codec.image_height=height;
    state->codec.input_components=3; state->codec.in_color_space=JCS_RGB;
    jpeg_set_defaults(&state->codec); jpeg_set_quality(&state->codec,int(quality),TRUE);
    jpeg_start_compress(&state->codec,TRUE);
    while (state->codec.next_scanline<state->codec.image_height) {
        checkProcessingCancellation();
        const uint32_t y = state->codec.next_scanline;
        const auto* pixels = read(y);
        if (!pixels) throw std::invalid_argument("Missing SDR JPEG row");
        hdr_hwy::encodeSdrRowRgb8(pixels, state->row.data(), static_cast<int>(width));
        JSAMPROW row=state->row.data(); jpeg_write_scanlines(&state->codec,&row,1);
        if ((y & 63u) == 0 || y + 1 == height) {
            reportHdrProgress(y + 1, height);
        }
    }
    jpeg_finish_compress(&state->codec); checkProcessingCancellation();
    return std::move(state->destination.bytes);
}

std::vector<uint8_t> jpegBase(const void* data,size_t size) {
    auto dec=decoder(data,size,false); const auto* base=uhdr_dec_get_base_image(dec.get());
    if (!base || !base->data || !base->data_sz) throw std::runtime_error("Missing HDR JPEG base");
    const auto* bytes=static_cast<const uint8_t*>(base->data); return {bytes,bytes+base->data_sz};
}

std::vector<uint8_t> replaceJPEGBase(const void* data,size_t size,const void* base,size_t baseSize) {
    auto dec=decoder(data,size,false);
    const auto* gain=uhdr_dec_get_gainmap_image(dec.get());
    auto* metadata=uhdr_dec_get_gainmap_metadata(dec.get());
    if (!gain || !metadata) throw std::runtime_error("Missing HDR JPEG gain map");
    Encoder enc(uhdr_create_encoder(),uhdr_release_encoder); if (!enc) throw std::bad_alloc();
    auto b=compressed(base,baseSize),g=compressed(gain->data,gain->data_sz);
    checked(uhdr_enc_set_compressed_image(enc.get(),&b,UHDR_BASE_IMG));
    checked(uhdr_enc_set_gainmap_image(enc.get(),&g,metadata)); return stream(enc.get());
}

namespace {

void setEncoderRawPlane(uhdr_codec_private_t* enc, uint32_t width, uint32_t height,
                        uint32_t baseColor, bool hdr, const void* data) {
    if (!data) throw std::invalid_argument("Missing compact JPEG input");
    uhdr_raw_image_t image{};
    image.fmt = hdr ? UHDR_IMG_FMT_64bppRGBAHalfFloat : UHDR_IMG_FMT_32bppRGBA8888;
    image.cg = baseColor == kHdrColorDisplayP3 ? UHDR_CG_DISPLAY_P3 : UHDR_CG_BT_709;
    image.ct = hdr ? UHDR_CT_LINEAR : UHDR_CT_SRGB;
    image.range = UHDR_CR_FULL_RANGE;
    image.w = width;
    image.h = height;
    image.stride[0] = width;
    image.planes[0] = const_cast<void*>(data);
    checked(uhdr_enc_set_raw_image(enc, &image, hdr ? UHDR_HDR_IMG : UHDR_SDR_IMG));
}

void packAndSupplyPlane(uhdr_codec_private_t* enc, uint32_t width, uint32_t height,
                        uint32_t baseColor, bool hdr, const ImageData& plane,
                        bool deriveSdrFromHdr, float* outHeadroom) {
    if (plane.width != int(width) || plane.height != int(height) ||
        plane.pixels.size() != size_t(width) * height) {
        throw std::invalid_argument("HDR JPEG plane dimensions mismatch");
    }
    std::atomic<bool> overflow{false};
    if (hdr) {
        std::vector<uint16_t> packed(size_t(width) * height * 4);
        std::vector<float> rowHeadrooms(height, 1.0f);
        parallelRowRanges(int(height), int(width), [&](int firstRow, int lastRow) {
            for (int y = firstRow; y < lastRow; ++y) {
                try {
                    rowHeadrooms[size_t(y)] = packJPEGInput(
                        plane.pixels.data() + size_t(y) * width, width, true, baseColor,
                        packed.data() + size_t(y) * width * 4);
                } catch (const std::overflow_error&) {
                    overflow.store(true, std::memory_order_relaxed);
                    return;
                }
            }
        });
        if (overflow.load(std::memory_order_relaxed))
            throw std::overflow_error("HDR JPEG exceeds finite half-float codec range");
        float headroom = 1.0f;
        for (float rowPeak : rowHeadrooms) headroom = std::max(headroom, rowPeak);
        if (outHeadroom) *outHeadroom = headroom;
        checkProcessingCancellation();
        setEncoderRawPlane(enc, width, height, baseColor, true, packed.data());
        return;
    }
    std::vector<uint8_t> packed(size_t(width) * height * 4);
    parallelRowRanges(int(height), int(width), [&](int firstRow, int lastRow) {
        std::vector<RGB> derivedRow;
        if (deriveSdrFromHdr) derivedRow.resize(width);
        for (int y = firstRow; y < lastRow; ++y) {
            const RGB* srcRow = plane.pixels.data() + size_t(y) * width;
            if (deriveSdrFromHdr) {
                for (uint32_t x = 0; x < width; ++x) derivedRow[x] = cameraSdrPixel(srcRow[x]);
                srcRow = derivedRow.data();
            }
            try {
                packJPEGInput(srcRow, width, false, baseColor, packed.data() + size_t(y) * width * 4);
            } catch (const std::overflow_error&) {
                overflow.store(true, std::memory_order_relaxed);
                return;
            }
        }
    });
    if (overflow.load(std::memory_order_relaxed))
        throw std::overflow_error("HDR JPEG exceeds finite half-float codec range");
    checkProcessingCancellation();
    setEncoderRawPlane(enc, width, height, baseColor, false, packed.data());
}

std::vector<uint8_t> finishEncodeJPEG(Encoder& enc, uint32_t quality, float headroom,
                                      const JPEGTransformBase& transformBase) {
    checked(uhdr_enc_set_quality(enc.get(), quality, UHDR_BASE_IMG));
    checked(uhdr_enc_set_quality(enc.get(), quality, UHDR_GAIN_MAP_IMG));
    checked(uhdr_enc_set_using_multi_channel_gainmap(enc.get(), 1));
    checked(uhdr_enc_set_gainmap_scale_factor(enc.get(), 1));
    checked(uhdr_enc_set_preset(enc.get(), UHDR_USAGE_BEST_QUALITY));
    // Ultra HDR 要求 capacity_max > capacity_min；工作图的 measured headroom 仍可为 1。
    // 留出可由 ISO rational 和 XMP 小数共同表达的最小间隔，避免暗片生成非法文件。
    const float capacity = std::max(1.001f, headroom);
    checked(uhdr_enc_set_target_display_peak_brightness(enc.get(), std::min(capacity * 203, 10000.0f)));
    checkProcessingCancellation();
    reportHdrProgress(100, 1000);
    auto encoded = stream(enc.get());
    enc.reset();
    checkProcessingCancellation();
    reportHdrProgress(750, 1000);
    // 第二次只封装已生成的 JPEG，同时更新真实成片容量与可选基图 EXIF；不受 setter 的 10000-nit 上限限制。
    auto dec = decoder(encoded.data(), encoded.size(), false);
    auto metadata = *uhdr_dec_get_gainmap_metadata(dec.get());
    metadata.hdr_capacity_max = capacity;
    const auto* base = uhdr_dec_get_base_image(dec.get());
    const auto* gain = uhdr_dec_get_gainmap_image(dec.get());
    if (!base || !gain) throw std::runtime_error("Missing freshly encoded base or gain map");
    std::vector<uint8_t> transformedBase;
    const void* basePtr = base->data;
    size_t baseSz = base->data_sz;
    if (transformBase) {
        std::vector<uint8_t> baseCopy(static_cast<const uint8_t*>(base->data),
                                      static_cast<const uint8_t*>(base->data) + base->data_sz);
        transformedBase = transformBase(baseCopy);
        if (transformedBase.empty()) throw std::runtime_error("Empty transformed HDR JPEG base");
        basePtr = transformedBase.data();
        baseSz = transformedBase.size();
    }
    Encoder packed(uhdr_create_encoder(), uhdr_release_encoder);
    if (!packed) throw std::bad_alloc();
    auto b = compressed(basePtr, baseSz), g = compressed(gain->data, gain->data_sz);
    checked(uhdr_enc_set_compressed_image(packed.get(), &b, UHDR_BASE_IMG));
    checked(uhdr_enc_set_gainmap_image(packed.get(), &g, &metadata));
    dec.reset();
    std::vector<uint8_t>().swap(encoded);
    std::vector<uint8_t>().swap(transformedBase);
    reportHdrProgress(900, 1000);
    auto output = stream(packed.get());
    checkProcessingCancellation();
    reportHdrProgress(1000, 1000);
    return output;
}

} // namespace

std::vector<uint8_t> encodeJPEG(const HDRImagePair& image,uint32_t quality,uint32_t baseColor,
    const JPEGTransformBase& transformBase) {
    if (quality<1 || quality>100 || (baseColor!=kHdrColorSrgb && baseColor!=kHdrColorDisplayP3))
        throw std::invalid_argument("Invalid HDR JPEG quality or gamut");
    const uint32_t width=uint32_t(image.hdr.width),height=uint32_t(image.hdr.height);
    if (!width || !height || width>kMaxJpegSide || height>kMaxJpegSide || uint64_t(width)*height>kMaxSourcePixels)
        throw std::invalid_argument("HDR JPEG exceeds codec dimension ceiling");
    Encoder enc(uhdr_create_encoder(),uhdr_release_encoder); if (!enc) throw std::bad_alloc();
    float headroom = 1.0f;
    // uhdr_enc_set_raw_image copies each plane immediately, so packed buffers are freed before the next step.
    packAndSupplyPlane(enc.get(), width, height, baseColor, true, image.hdr, false, &headroom);
    reportHdrProgress(200, 1000);
    const bool lazySdr = image.sdr.pixels.empty() && image.derivedSdr;
    packAndSupplyPlane(enc.get(), width, height, baseColor, false, lazySdr ? image.hdr : image.sdr, lazySdr, nullptr);
    reportHdrProgress(400, 1000);
    HdrProgressSubrangeScope sub(400, 1000);
    return finishEncodeJPEG(enc, quality, headroom, transformBase);
}

std::vector<uint8_t> encodeJPEGPlanes(uint32_t width, uint32_t height, uint32_t quality,
    uint32_t baseColor, const JPEGPlaneProducer& produce,
    const JPEGTransformBase& transformBase) {
    if (!width || !height || width > kMaxJpegSide || height > kMaxJpegSide ||
        uint64_t(width) * height > kMaxSourcePixels ||
        quality < 1 || quality > 100 || !produce ||
        (baseColor != kHdrColorSrgb && baseColor != kHdrColorDisplayP3))
        throw std::invalid_argument("Invalid compact HDR JPEG input");
    Encoder enc(uhdr_create_encoder(), uhdr_release_encoder);
    if (!enc) throw std::bad_alloc();
    float headroom = 1.0f;
    checkProcessingCancellation();
    produce(true, [&](ImageData hdrPlane) {
        packAndSupplyPlane(enc.get(), width, height, baseColor, true, hdrPlane, false, &headroom);
    });
    reportHdrProgress(200, 1000);
    checkProcessingCancellation();
    produce(false, [&](ImageData sdrPlane) {
        packAndSupplyPlane(enc.get(), width, height, baseColor, false, sdrPlane, false, nullptr);
    });
    reportHdrProgress(400, 1000);
    HdrProgressSubrangeScope sub(400, 1000);
    return finishEncodeJPEG(enc, quality, headroom, transformBase);
}

float packJPEGInput(const RGB* pixels, size_t count, bool hdr, uint32_t baseColor, void* output) {
    if (baseColor != kHdrColorSrgb && baseColor != kHdrColorDisplayP3) {
        throw std::invalid_argument("Invalid HDR JPEG gamut");
    }
    const bool displayP3 = (baseColor == kHdrColorDisplayP3);
    if (hdr) {
        float headroom = 1.0f;
        if (!hdr_hwy::packJpegHdrHalf(pixels, count, displayP3, static_cast<uint16_t*>(output), headroom)) {
            throw std::overflow_error("HDR JPEG exceeds finite half-float codec range");
        }
        return headroom;
    }
    if (!hdr_hwy::packJpegSdrRgba8(pixels, count, displayP3, static_cast<uint8_t*>(output))) {
        throw std::overflow_error("HDR JPEG exceeds finite half-float codec range");
    }
    return 1.0f;
}

std::vector<uint8_t> encodeJPEGInputs(uint32_t width, uint32_t height, uint32_t quality,
    uint32_t baseColor, float headroom, const JPEGInputBorrower& borrow,
    const JPEGTransformBase& transformBase) {
    if (!width || !height || width > kMaxJpegSide || height > kMaxJpegSide || uint64_t(width) * height > kMaxSourcePixels ||
        quality < 1 || quality > 100 || !borrow || !std::isfinite(headroom) || headroom < 1 ||
        (baseColor != kHdrColorSrgb && baseColor != kHdrColorDisplayP3))
        throw std::invalid_argument("Invalid compact HDR JPEG input");
    Encoder enc(uhdr_create_encoder(),uhdr_release_encoder); if (!enc) throw std::bad_alloc();
    for (bool hdr : {true, false}) {
        checkProcessingCancellation();
        borrow(hdr, [&](const void* data) {
            setEncoderRawPlane(enc.get(), width, height, baseColor, hdr, data);
        });
    }
    return finishEncodeJPEG(enc, quality, headroom, transformBase);
}

namespace {

class JpegScanlineStream {
    jpeg_decompress_struct codec_{};
    JPEGError err_{};
    bool created_ = false;
    bool started_ = false;
    bool isYcbcr_ = false;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t components_ = 0;
    uint32_t nextRow_ = 0;

public:
    JpegScanlineStream() = default;
    JpegScanlineStream(const JpegScanlineStream&) = delete;
    JpegScanlineStream& operator=(const JpegScanlineStream&) = delete;
    ~JpegScanlineStream() { close(); }

    void close() noexcept {
        if (created_) {
            jpeg_destroy_decompress(&codec_);
            created_ = false;
            started_ = false;
        }
        width_ = height_ = components_ = nextRow_ = 0;
    }

    void open(const uint8_t* bytes, size_t size, bool monochrome, bool fancyUpsampling, bool keepYcbcr = false) {
        close();
        if (!bytes || !size) throw std::runtime_error("Empty JPEG stream");
        codec_.err = jpeg_std_error(&err_.manager);
        err_.manager.error_exit = [](j_common_ptr p) {
            std::longjmp(reinterpret_cast<JPEGError*>(p->err)->jump, 1);
        };
        if (setjmp(err_.jump)) {
            close();
            throw std::runtime_error("Cannot open streaming JPEG decompressor");
        }
        jpeg_create_decompress(&codec_);
        created_ = true;
        jpeg_mem_src(&codec_, bytes, size);
        jpeg_read_header(&codec_, TRUE);
        if (!codec_.image_width || !codec_.image_height ||
            uint64_t(codec_.image_width) * codec_.image_height > kMaxSourcePixels) {
            close();
            throw std::invalid_argument("JPEG dimensions exceed source budget");
        }
        const bool ycbcr = !monochrome && keepYcbcr && codec_.jpeg_color_space == JCS_YCbCr;
        codec_.out_color_space = monochrome ? JCS_GRAYSCALE : (ycbcr ? JCS_YCbCr : JCS_RGB);
        codec_.dct_method = JDCT_ISLOW;
        codec_.do_fancy_upsampling = fancyUpsampling ? TRUE : FALSE;
        jpeg_calc_output_dimensions(&codec_);
        if (jpeg_has_multiple_scans(&codec_)) {
            const uint64_t coeffs = uint64_t(codec_.image_width) * codec_.image_height *
                                    codec_.num_components * 2 + 262144;
            admitStreamingMemory(coeffs);
        }
        jpeg_start_decompress(&codec_);
        started_ = true;
        width_ = codec_.output_width;
        height_ = codec_.output_height;
        components_ = uint32_t(codec_.output_components);
        isYcbcr_ = ycbcr;
        nextRow_ = 0;
    }

    void readRow(uint8_t* dst) {
        if (!started_ || nextRow_ >= height_) {
            throw std::runtime_error("JPEG scanline stream read past end");
        }
        if (setjmp(err_.jump)) {
            close();
            throw std::runtime_error("Truncated JPEG scanline");
        }
        JSAMPROW line = dst;
        if (!jpeg_read_scanlines(&codec_, &line, 1)) {
            close();
            throw std::runtime_error("Truncated JPEG scanline");
        }
        ++nextRow_;
        if (nextRow_ == height_) {
            jpeg_finish_decompress(&codec_);
            started_ = false;
        }
    }

    uint32_t width() const noexcept { return width_; }
    uint32_t height() const noexcept { return height_; }
    uint32_t components() const noexcept { return components_; }
    uint32_t nextRow() const noexcept { return nextRow_; }
    bool isYcbcr() const noexcept { return isYcbcr_; }
    bool active() const noexcept { return created_; }
};

class GainRowWindow {
    struct Entry {
        uint32_t row = 0;
        std::vector<uint8_t> data;
    };
    JpegScanlineStream stream_;
    std::deque<Entry> rows_;
    size_t rowBytes_ = 0;

public:
    void open(const uint8_t* bytes, size_t size, bool monochrome) {
        close();
        stream_.open(bytes, size, monochrome, false);
        rowBytes_ = size_t(stream_.width()) * stream_.components();
    }

    void close() noexcept {
        rows_.clear();
        stream_.close();
        rowBytes_ = 0;
    }

    void ensureRange(uint32_t minY, uint32_t maxY) {
        while (!rows_.empty() && rows_.front().row < minY) {
            rows_.pop_front();
        }
        while (stream_.nextRow() <= maxY && stream_.nextRow() < stream_.height()) {
            const uint32_t y = stream_.nextRow();
            std::vector<uint8_t> buf(rowBytes_);
            stream_.readRow(buf.data());
            if (y >= minY) {
                rows_.push_back({y, std::move(buf)});
            }
        }
    }

    const uint8_t* row(uint32_t y) const {
        if (rows_.empty() || y < rows_.front().row || y > rows_.back().row) {
            throw std::runtime_error("Gain-map row outside sliding window");
        }
        return rows_[size_t(y - rows_.front().row)].data.data();
    }
};

inline std::pair<uint32_t, uint32_t> inverseOrientCoord(
    uint32_t ox, uint32_t oy, uint32_t bw, uint32_t bh, uint32_t orientation) noexcept {
    switch (orientation) {
        case 2: return {bw - 1 - ox, oy};
        case 3: return {bw - 1 - ox, bh - 1 - oy};
        case 4: return {ox, bh - 1 - oy};
        case 5: return {oy, ox};
        case 6: return {oy, bh - 1 - ox};
        case 7: return {bw - 1 - oy, bh - 1 - ox};
        case 8: return {bw - 1 - oy, ox};
        default: return {ox, oy};
    }
}

struct JpegRowStreamState {
    std::vector<uint8_t> baseBytes;
    std::vector<uint8_t> gainBytes;
    uint32_t bw = 0, bh = 0, gw = 0, gh = 0, gc = 0;
    uint32_t outW = 0, outH = 0, orientation = 1;
    bool appleLinear = false;
    float appleHeadroom = 1.0f;
    uhdr_color_gamut_t baseGamut = UHDR_CG_BT_709;
    uhdr_color_gamut_t hdrGamut = UHDR_CG_BT_709;
    ultrahdr::uhdr_gainmap_metadata_ext_t metadata{"1.0"};
    std::unique_ptr<ultrahdr::GainLUT> gainLUT;
    ultrahdr::ColorTransformFn sdrGamutFn = nullptr;
    ultrahdr::ColorTransformFn hdrGamutFn = nullptr;
    bool aspectMatch = true;
    bool integerScale = false;
    float scaleX = 1.0f;
    float scaleY = 1.0f;
    int scaleRnd = 1;
    std::unique_ptr<ultrahdr::ShepardsIDW> idwTable;
    std::array<float, 256> srgbLinear{};
    std::array<float, 256> inverse709{};

    // Streaming state (orientation 1 or 2)
    JpegScanlineStream baseStream;
    GainRowWindow gainWindow;
    int activePass = -1; // -1 none, 1 hdr, 0 sdr
    uint32_t expectedNextRow = 0;

    // Compact 8-bit buffers (orientation 3..8)
    std::vector<uint8_t> compactBase;
    std::vector<uint8_t> compactGain;
    bool compactBaseYcbcr = false;
    int compactPassLoaded = -1; // -1 none, 1 hdr, 0 sdr

    std::function<void()> onFinish;

    void release() noexcept {
        baseStream.close();
        gainWindow.close();
        std::vector<uint8_t>().swap(compactBase);
        std::vector<uint8_t>().swap(compactGain);
        std::vector<uint8_t>().swap(baseBytes);
        std::vector<uint8_t>().swap(gainBytes);
        compactPassLoaded = -1;
        activePass = -1;
    }
    ~JpegRowStreamState() { release(); }

    template <class RowFn>
    ultrahdr::Color evalIsoHdr(uint32_t sx, uint32_t sy, const uint8_t* px8, bool isYcbcr, const RowFn& gainRow) const {
        ultrahdr::Color rgbSdr;
        if (isYcbcr) {
            const ultrahdr::Color yuv{{{
                static_cast<float>(px8[0]) * (1.0f / 255.0f),
                static_cast<float>(int(px8[1]) - 128) * (1.0f / 255.0f),
                static_cast<float>(int(px8[2]) - 128) * (1.0f / 255.0f)
            }}};
            rgbSdr = ultrahdr::srgbInvOetfLUT(ultrahdr::p3YuvToRgb(yuv));
        } else {
            rgbSdr = ultrahdr::Color{{{srgbLinear[px8[0]], srgbLinear[px8[1]], srgbLinear[px8[2]]}}};
        }
        rgbSdr = sdrGamutFn(rgbSdr);
        auto mapU8 = [](uint8_t v) { return static_cast<float>(v) / 255.0f; };
        ultrahdr::Color rgbHdr{};
        if (gc == 1) {
            float gain = 0.0f;
            if (aspectMatch && integerScale) {
                const size_t xl = std::min<size_t>(sx / size_t(scaleRnd), gw - 1);
                const size_t xu = std::min<size_t>(xl + 1, gw - 1);
                const size_t yl = std::min<size_t>(sy / size_t(scaleRnd), gh - 1);
                const size_t yu = std::min<size_t>(yl + 1, gh - 1);
                const uint8_t* rl = gainRow(uint32_t(yl));
                const uint8_t* ru = (yu == yl) ? rl : gainRow(uint32_t(yu));
                const float e1 = mapU8(rl[xl]), e2 = mapU8(ru[xl]), e3 = mapU8(rl[xu]), e4 = mapU8(ru[xu]);
                const size_t ox = sx % size_t(scaleRnd), oy = sy % size_t(scaleRnd);
                float* w = idwTable->mWeights;
                if (xl == xu && yl == yu) w = idwTable->mWeightsC;
                else if (xl == xu) w = idwTable->mWeightsNR;
                else if (yl == yu) w = idwTable->mWeightsNB;
                w += oy * size_t(scaleRnd) * 4 + ox * 4;
                gain = e1 * w[0] + e2 * w[1] + e3 * w[2] + e4 * w[3];
            } else {
                const float xm = float(sx) / scaleX;
                const float ym = float(sy) / (aspectMatch ? scaleX : scaleY);
                const size_t xl = std::min<size_t>(size_t(std::floor(xm)), gw - 1);
                const size_t xu = std::min<size_t>(xl + 1, gw - 1);
                const size_t yl = std::min<size_t>(size_t(std::floor(ym)), gh - 1);
                const size_t yu = std::min<size_t>(yl + 1, gh - 1);
                const uint8_t* rl = gainRow(uint32_t(yl));
                const uint8_t* ru = (yu == yl) ? rl : gainRow(uint32_t(yu));
                const float e1 = mapU8(rl[xl]), e2 = mapU8(ru[xl]), e3 = mapU8(rl[xu]), e4 = mapU8(ru[xu]);
                auto dist = [](float dx, float dy) { return std::sqrt(dx * dx + dy * dy); };
                const float d1 = dist(xm - float(xl), ym - float(yl));
                const float d2 = dist(xm - float(xl), ym - float(yu));
                const float d3 = dist(xm - float(xu), ym - float(yl));
                const float d4 = dist(xm - float(xu), ym - float(yu));
                if (d1 == 0.0f) gain = e1;
                else if (d2 == 0.0f) gain = e2;
                else if (d3 == 0.0f) gain = e3;
                else if (d4 == 0.0f) gain = e4;
                else {
                    const float w1 = 1.0f / d1, w2 = 1.0f / d2, w3 = 1.0f / d3, w4 = 1.0f / d4;
                    const float tot = w1 + w2 + w3 + w4;
                    gain = e1 * (w1 / tot) + e2 * (w2 / tot) + e3 * (w3 / tot) + e4 * (w4 / tot);
                }
            }
            rgbHdr = ultrahdr::applyGainLUT(rgbSdr, gain, *gainLUT, const_cast<ultrahdr::uhdr_gainmap_metadata_ext_t*>(&metadata));
        } else {
            ultrahdr::Color gain{};
            if (aspectMatch && integerScale) {
                const size_t xl = std::min<size_t>(sx / size_t(scaleRnd), gw - 1);
                const size_t xu = std::min<size_t>(xl + 1, gw - 1);
                const size_t yl = std::min<size_t>(sy / size_t(scaleRnd), gh - 1);
                const size_t yu = std::min<size_t>(yl + 1, gh - 1);
                const uint8_t* rl = gainRow(uint32_t(yl));
                const uint8_t* ru = (yu == yl) ? rl : gainRow(uint32_t(yu));
                auto px = [&](const uint8_t* r, size_t c) {
                    return ultrahdr::Color{{{mapU8(r[c * 3]), mapU8(r[c * 3 + 1]), mapU8(r[c * 3 + 2])}}};
                };
                const auto c1 = px(rl, xl), c2 = px(ru, xl), c3 = px(rl, xu), c4 = px(ru, xu);
                const size_t ox = sx % size_t(scaleRnd), oy = sy % size_t(scaleRnd);
                float* w = idwTable->mWeights;
                if (xl == xu && yl == yu) w = idwTable->mWeightsC;
                else if (xl == xu) w = idwTable->mWeightsNR;
                else if (yl == yu) w = idwTable->mWeightsNB;
                w += oy * size_t(scaleRnd) * 4 + ox * 4;
                gain = c1 * w[0] + c2 * w[1] + c3 * w[2] + c4 * w[3];
            } else {
                const float xm = float(sx) / scaleX;
                const float ym = float(sy) / (aspectMatch ? scaleX : scaleY);
                const size_t xl = std::min<size_t>(size_t(std::floor(xm)), gw - 1);
                const size_t xu = std::min<size_t>(xl + 1, gw - 1);
                const size_t yl = std::min<size_t>(size_t(std::floor(ym)), gh - 1);
                const size_t yu = std::min<size_t>(yl + 1, gh - 1);
                const uint8_t* rl = gainRow(uint32_t(yl));
                const uint8_t* ru = (yu == yl) ? rl : gainRow(uint32_t(yu));
                auto px = [&](const uint8_t* r, size_t c) {
                    return ultrahdr::Color{{{mapU8(r[c * 3]), mapU8(r[c * 3 + 1]), mapU8(r[c * 3 + 2])}}};
                };
                const auto c1 = px(rl, xl), c2 = px(ru, xl), c3 = px(rl, xu), c4 = px(ru, xu);
                auto dist = [](float dx, float dy) { return std::sqrt(dx * dx + dy * dy); };
                const float d1 = dist(xm - float(xl), ym - float(yl));
                const float d2 = dist(xm - float(xl), ym - float(yu));
                const float d3 = dist(xm - float(xu), ym - float(yl));
                const float d4 = dist(xm - float(xu), ym - float(yu));
                if (d1 == 0.0f) gain = c1;
                else if (d2 == 0.0f) gain = c2;
                else if (d3 == 0.0f) gain = c3;
                else if (d4 == 0.0f) gain = c4;
                else {
                    const float w1 = 1.0f / d1, w2 = 1.0f / d2, w3 = 1.0f / d3, w4 = 1.0f / d4;
                    const float tot = w1 + w2 + w3 + w4;
                    gain = c1 * (w1 / tot) + c2 * (w2 / tot) + c3 * (w3 / tot) + c4 * (w4 / tot);
                }
            }
            rgbHdr = ultrahdr::applyGainLUT(rgbSdr, gain, *gainLUT, const_cast<ultrahdr::uhdr_gainmap_metadata_ext_t*>(&metadata));
        }
        rgbHdr = hdrGamutFn(rgbHdr);
        rgbHdr = ultrahdr::clampPixelFloatLinear(rgbHdr);
        const uint64_t f16 = ultrahdr::colorToRgbaF16(rgbHdr);
        uint16_t h[4];
        std::memcpy(h, &f16, sizeof(h));
        return ultrahdr::Color{{{halfToFloat(h[0]), halfToFloat(h[1]), halfToFloat(h[2])}}};
    }

    template <class RowFn>
    RGB evalHdrPixel(uint32_t sx, uint32_t sy, const uint8_t* px8, bool isYcbcr, const RowFn& gainRow) const {
        if (!appleLinear) {
            const auto hdrColor = evalIsoHdr(sx, sy, px8, isYcbcr, gainRow);
            return toSRGB({hdrColor.r, hdrColor.g, hdrColor.b}, hdrGamut);
        }
        const RGB sdr = toSRGB({srgbLinear[px8[0]], srgbLinear[px8[1]], srgbLinear[px8[2]]}, baseGamut);
        const float g = sampleResample(int(sx), int(sy), int(gw), int(gh), int(bw), int(bh),
            [&](int gx, int gy) -> RGB {
                const float v = inverse709[gainRow(uint32_t(gy))[gx]];
                return {v, v, v};
            }).r;
        const float boost = 1.0f + (appleHeadroom - 1.0f) * g;
        return {sdr.r * boost, sdr.g * boost, sdr.b * boost};
    }

    RGB evalSdrPixel(const uint8_t* px8, bool isYcbcr = false) const {
        if (isYcbcr) {
            const ultrahdr::Color yuv{{{
                static_cast<float>(px8[0]) * (1.0f / 255.0f),
                static_cast<float>(int(px8[1]) - 128) * (1.0f / 255.0f),
                static_cast<float>(int(px8[2]) - 128) * (1.0f / 255.0f)
            }}};
            const auto rgb = ultrahdr::p3YuvToRgb(yuv);
            const auto r8 = uint8_t(std::clamp(int(std::lround(rgb.r * 255.0f)), 0, 255));
            const auto g8 = uint8_t(std::clamp(int(std::lround(rgb.g * 255.0f)), 0, 255));
            const auto b8 = uint8_t(std::clamp(int(std::lround(rgb.b * 255.0f)), 0, 255));
            return toSRGB({srgbLinear[r8], srgbLinear[g8], srgbLinear[b8]}, baseGamut);
        }
        return toSRGB({srgbLinear[px8[0]], srgbLinear[px8[1]], srgbLinear[px8[2]]}, baseGamut);
    }

    std::pair<uint32_t, uint32_t> gainRowRange(uint32_t sy) const noexcept {
        if (!appleLinear) {
            if (aspectMatch && integerScale) {
                const uint32_t yl = std::min<uint32_t>(sy / uint32_t(scaleRnd), gh - 1);
                return {yl, std::min<uint32_t>(yl + 1, gh - 1)};
            }
            const float ym = float(sy) / (aspectMatch ? scaleX : scaleY);
            const uint32_t yl = std::min<uint32_t>(uint32_t(std::floor(ym)), gh - 1);
            return {yl, std::min<uint32_t>(yl + 1, gh - 1)};
        }
        if (bh < gh) {
            const uint64_t top = uint64_t(sy) * gh;
            const uint64_t bottom = uint64_t(sy + 1) * gh;
            const uint32_t y0 = uint32_t(top / bh);
            const uint32_t y1 = uint32_t((bottom - 1) / bh);
            return {y0, std::min<uint32_t>(y1, gh - 1)};
        }
        if (bh == gh) return {sy, sy};
        const double yMap = gh > 1 ? std::clamp(double(sy) * (gh - 1) / (bh - 1), 0.0, double(gh - 1)) : 0.0;
        const uint32_t y0 = uint32_t(yMap);
        return {y0, std::min<uint32_t>(y0 + 1, gh - 1)};
    }

    void loadCompactIfNeeded(bool hdr) {
        const int wantPass = hdr ? 1 : 0;
        if (compactPassLoaded == wantPass) return;
        const uint64_t baseSizeBytes = uint64_t(bw) * bh * 3;
        const uint64_t gainSizeBytes = hdr ? uint64_t(gw) * gh * gc : 0;
        if (compactBase.empty()) {
            admitStreamingMemory(baseSizeBytes + gainSizeBytes + (32ull << 20));
        }
        // Pass 2 (SDR) decodes directly to RGB with fancy upsampling, matching decodeSDRJPEG bit-for-bit,
        // reusing the compactBase allocation after pass 1 already freed compactGain.
        if (compactPassLoaded != -1 && !hdr && !compactBaseYcbcr) {
            compactPassLoaded = 0;
            return;
        }
        {
            JpegScanlineStream s;
            s.open(baseBytes.data(), baseBytes.size(), false, appleLinear || !hdr, !appleLinear && hdr);
            if (s.width() != bw || s.height() != bh || s.components() != 3) {
                throw Error(RenderStatus::ProcessingError, kHdrReasonInvalidBuffer, kHdrFieldSource,
                            "HDR JPEG base canvas mismatch");
            }
            compactBaseYcbcr = s.isYcbcr();
            compactBase.resize(size_t(baseSizeBytes));
            for (uint32_t y = 0; y < bh; ++y) {
                if ((y & 63u) == 0) checkProcessingCancellation();
                s.readRow(compactBase.data() + size_t(y) * bw * 3);
            }
        }
        if (hdr) {
            JpegScanlineStream gs;
            gs.open(gainBytes.data(), gainBytes.size(), gc == 1, false);
            if (gs.width() != gw || gs.height() != gh || gs.components() != gc) {
                throw Error(RenderStatus::ProcessingError, kHdrReasonInvalidBuffer, kHdrFieldSource,
                            "HDR JPEG gain-map canvas mismatch");
            }
            compactGain.resize(size_t(gainSizeBytes));
            for (uint32_t y = 0; y < gh; ++y) {
                if ((y & 63u) == 0) checkProcessingCancellation();
                gs.readRow(compactGain.data() + size_t(y) * gw * gc);
            }
        }
        compactPassLoaded = wantPass;
    }
};

} // namespace

HDRRowSource openJPEGRows(std::shared_ptr<std::vector<uint8_t>> bytes,
                          uint32_t orientation, uint32_t protocol,
                          float headroom, const AppleGainMapMetadata& apple,
                          uint32_t declaredColor,
                          std::function<void()> onFinish) {
    if (!bytes || bytes->empty()) {
        throw Error(RenderStatus::IoError, kHdrReasonInputIo, kHdrFieldPath, "Empty HDR JPEG source");
    }
    const uint32_t normOrientation = (orientation >= 1 && orientation <= 8) ? orientation : 1;
    auto parts = jpegParts(bytes->data(), bytes->size());
    if (parts.base.empty() || parts.gain.empty()) {
        throw Error(RenderStatus::ProcessingError, kHdrReasonMalformedAux, kHdrFieldSource,
                    "Incomplete HDR JPEG primary or gain map");
    }

    ultrahdr::JpegDecoderHelper baseParser, gainParser;
    checked(baseParser.parseImage(parts.base.data(), parts.base.size()));
    checked(gainParser.parseImage(parts.gain.data(), parts.gain.size()));
    const uint32_t bw = baseParser.getDecompressedImageWidth();
    const uint32_t bh = baseParser.getDecompressedImageHeight();
    const uint32_t gw = gainParser.getDecompressedImageWidth();
    const uint32_t gh = gainParser.getDecompressedImageHeight();
    const uint32_t gc = gainParser.getNumComponentsInImage();
    if (!bw || !bh || uint64_t(bw) * bh > kMaxSourcePixels ||
        !gw || !gh || uint64_t(gw) * gh > kMaxSourcePixels) {
        throw std::invalid_argument("Ultra HDR JPEG dimensions exceed source budget");
    }
    if (!baseParser.getICCSize() && declaredColor != kHdrColorSrgb) {
        throw Error(RenderStatus::Unsupported, kHdrReasonUnsupportedColor, kHdrFieldSource,
                    "Missing HDR JPEG RGB profile");
    }
    const auto baseGamut = baseParser.getICCSize()
        ? ultrahdr::IccHelper::readIccColorGamut(baseParser.getICCPtr(), baseParser.getICCSize())
        : UHDR_CG_BT_709;
    if (baseGamut == UHDR_CG_UNSPECIFIED) {
        throw Error(RenderStatus::Unsupported, kHdrReasonUnsupportedColor, kHdrFieldSource,
                    "Unsupported HDR JPEG base color profile");
    }

    auto state = std::make_shared<JpegRowStreamState>();
    state->baseBytes = std::move(parts.base);
    state->gainBytes = std::move(parts.gain);
    state->bw = bw;
    state->bh = bh;
    state->gw = gw;
    state->gh = gh;
    state->gc = gc;
    state->orientation = normOrientation;
    state->outW = normOrientation >= 5 ? bh : bw;
    state->outH = normOrientation >= 5 ? bw : bh;
    state->baseGamut = baseGamut;
    state->onFinish = std::move(onFinish);

    for (size_t i = 0; i < 256; ++i) {
        const float v = float(i) / 255.0f;
        state->srgbLinear[i] = v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f);
        state->inverse709[i] = v < 0.081f ? v / 4.5f : std::pow((v + 0.099f) / 1.099f, 1.0f / 0.45f);
    }

    if (protocol == kHdrProtocolApple && !apple.logarithmic) {
        if (gc != 1 || !std::isfinite(headroom) || headroom < 1.0f) {
            throw std::invalid_argument("Invalid Apple JPEG gain map");
        }
        state->appleLinear = true;
        state->appleHeadroom = headroom;
    } else {
        uhdr_gainmap_metadata_t desc{};
        if (protocol == kHdrProtocolApple) {
            if (gc != 1 || !std::isfinite(headroom) || headroom < 1.0f) {
                throw std::invalid_argument("Invalid Apple JPEG gain map");
            }
            desc.hdr_capacity_min = 1.0f;
            desc.hdr_capacity_max = headroom;
            desc.use_base_cg = 1;
            for (int c = 0; c < 3; ++c) {
                desc.min_content_boost[c] = apple.minBoost;
                desc.max_content_boost[c] = apple.maxBoost;
                desc.gamma[c] = apple.gamma;
                desc.offset_sdr[c] = apple.offsetSDR;
                desc.offset_hdr[c] = apple.offsetHDR;
            }
            state->hdrGamut = baseGamut;
        } else {
            if (gc != 1 && gc != 3) {
                throw Error(RenderStatus::ProcessingError, kHdrReasonMalformedAux, kHdrFieldSource,
                            "Unsupported HDR JPEG gain-map components");
            }
            auto dec = decoder(bytes->data(), bytes->size(), false);
            const auto* metaPtr = uhdr_dec_get_gainmap_metadata(dec.get());
            if (!metaPtr) {
                throw Error(RenderStatus::ProcessingError, kHdrReasonMalformedAux, kHdrFieldSource,
                            "Missing Ultra HDR gain-map metadata");
            }
            desc = *metaPtr;
            const auto parsedGainCg = gainParser.getICCSize()
                ? ultrahdr::IccHelper::readIccColorGamut(gainParser.getICCPtr(), gainParser.getICCSize())
                : UHDR_CG_UNSPECIFIED;
            state->hdrGamut = (parsedGainCg == UHDR_CG_UNSPECIFIED) ? baseGamut : parsedGainCg;
        }
        state->metadata = ultrahdr::uhdr_gainmap_metadata_ext_t(desc, "1.0");
        state->sdrGamutFn = state->metadata.use_base_cg
            ? ultrahdr::identityConversion
            : ultrahdr::getGamutConversionFn(state->hdrGamut, baseGamut);
        state->hdrGamutFn = state->metadata.use_base_cg
            ? ultrahdr::getGamutConversionFn(state->hdrGamut, baseGamut)
            : ultrahdr::identityConversion;
        if (!state->sdrGamutFn || !state->hdrGamutFn) {
            throw Error(RenderStatus::Unsupported, kHdrReasonUnsupportedColor, kHdrFieldSource,
                        "Unsupported HDR JPEG gamut conversion");
        }
        state->gainLUT = std::make_unique<ultrahdr::GainLUT>(&state->metadata, 1.0f);
        const float primaryAspect = float(bw) / float(bh);
        const float gainAspect = float(gw) / float(gh);
        state->aspectMatch = (std::fabs(primaryAspect - gainAspect) / primaryAspect) <= 0.01f;
        state->scaleX = float(bw) / float(gw);
        state->scaleY = float(bh) / float(gh);
        if (state->aspectMatch) {
            state->integerScale = (state->scaleX == std::floor(state->scaleX));
            state->scaleRnd = std::max(1, int(std::roundf(state->scaleX)));
            if (state->integerScale) {
                state->idwTable = std::make_unique<ultrahdr::ShepardsIDW>(state->scaleRnd);
            }
        }
    }
    // Release full container buffer now that primary & gain JPEG slices are separated.
    bytes.reset();

    HDRRowSource rows;
    rows.width = state->outW;
    rows.height = state->outH;
    rows.read = [state](bool hdr, uint32_t first, uint32_t count, RGB* output) {
        checkProcessingCancellation();
        if (!output || !count || count > 256 || first > state->outH || count > state->outH - first) {
            throw std::invalid_argument("Invalid complete HDR JPEG source row range");
        }
        if (state->baseBytes.empty()) {
            throw std::runtime_error("HDR JPEG row source already finished");
        }
        if (state->orientation <= 2) {
            const int wantPass = hdr ? 1 : 0;
            if (state->activePass != wantPass || first != state->expectedNextRow) {
                if (first != 0) {
                    throw std::invalid_argument("HDR JPEG row stream must start from row 0");
                }
                state->baseStream.close();
                state->gainWindow.close();
                state->baseStream.open(state->baseBytes.data(), state->baseBytes.size(), false, state->appleLinear || !hdr, !state->appleLinear && hdr);
                if (state->baseStream.width() != state->bw || state->baseStream.height() != state->bh ||
                    state->baseStream.components() != 3) {
                    throw Error(RenderStatus::ProcessingError, kHdrReasonInvalidBuffer, kHdrFieldSource,
                                "HDR JPEG base canvas mismatch");
                }
                if (hdr) {
                    state->gainWindow.open(state->gainBytes.data(), state->gainBytes.size(), state->gc == 1);
                }
                state->activePass = wantPass;
                state->expectedNextRow = 0;
            }
            const bool flipH = (state->orientation == 2);
            const bool streamYcbcr = state->baseStream.isYcbcr();
            std::vector<uint8_t> baseRow(size_t(state->bw) * 3);
            for (uint32_t i = 0; i < count; ++i) {
                checkProcessingCancellation();
                const uint32_t sy = first + i;
                state->baseStream.readRow(baseRow.data());
                RGB* dstRow = output + size_t(i) * state->bw;
                if (hdr) {
                    const auto [minGy, maxGy] = state->gainRowRange(sy);
                    state->gainWindow.ensureRange(minGy, maxGy);
                    auto gainRowFn = [&](uint32_t gy) { return state->gainWindow.row(gy); };
                    for (uint32_t sx = 0; sx < state->bw; ++sx) {
                        const uint32_t ox = flipH ? (state->bw - 1 - sx) : sx;
                        dstRow[ox] = state->evalHdrPixel(sx, sy, baseRow.data() + size_t(sx) * 3, streamYcbcr, gainRowFn);
                    }
                } else {
                    for (uint32_t sx = 0; sx < state->bw; ++sx) {
                        const uint32_t ox = flipH ? (state->bw - 1 - sx) : sx;
                        dstRow[ox] = state->evalSdrPixel(baseRow.data() + size_t(sx) * 3, streamYcbcr);
                    }
                }
            }
            state->expectedNextRow = first + count;
            if (state->expectedNextRow == state->outH) {
                state->baseStream.close();
                state->gainWindow.close();
                if (hdr) std::vector<uint8_t>().swap(state->gainBytes);
                state->activePass = -1;
            }
            return;
        }

        // Oriented 3..8: compact 8-bit buffers (3 B/px base + 1..3 B/px gain released after pass 1).
        state->loadCompactIfNeeded(hdr);
        if (hdr && state->compactGain.empty()) {
            throw std::runtime_error("HDR JPEG gain-map buffer already released");
        }
        auto gainRowFn = [&](uint32_t gy) {
            return state->compactGain.data() + size_t(gy) * state->gw * state->gc;
        };
        parallelRowRanges(int(count), int(state->outW), [&](int r0, int r1) {
            for (int r = r0; r < r1; ++r) {
                const uint32_t oy = first + uint32_t(r);
                RGB* dstRow = output + size_t(r) * state->outW;
                if (hdr) {
                    for (uint32_t ox = 0; ox < state->outW; ++ox) {
                        const auto [sx, sy] = inverseOrientCoord(ox, oy, state->bw, state->bh, state->orientation);
                        const uint8_t* rgb8 = state->compactBase.data() + (size_t(sy) * state->bw + sx) * 3;
                        dstRow[ox] = state->evalHdrPixel(sx, sy, rgb8, state->compactBaseYcbcr, gainRowFn);
                    }
                } else {
                    for (uint32_t ox = 0; ox < state->outW; ++ox) {
                        const auto [sx, sy] = inverseOrientCoord(ox, oy, state->bw, state->bh, state->orientation);
                        const uint8_t* rgb8 = state->compactBase.data() + (size_t(sy) * state->bw + sx) * 3;
                        dstRow[ox] = state->evalSdrPixel(rgb8, state->compactBaseYcbcr);
                    }
                }
            }
        });
        if (hdr && first + count == state->outH) {
            std::vector<uint8_t>().swap(state->compactGain);
            std::vector<uint8_t>().swap(state->gainBytes);
        }
    };
    rows.finish = [state] {
        auto finishCb = std::move(state->onFinish);
        state->release();
        if (finishCb) finishCb();
    };
    return rows;
}
} // namespace sony2fuji::hdr
