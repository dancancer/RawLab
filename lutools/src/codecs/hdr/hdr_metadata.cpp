#include "codecs/hdr/hdr_metadata.h"
#include "codecs/hdr/hdr_image.h"
#include "codecs/raster/tiff_ifd.h"
#include <lcms2.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <limits>
#include <fstream>
#include <set>
#include <sstream>
#include <locale>
#include <image_io/xml/xml_reader.h>
#include <image_io/xml/xml_handler.h>
#include <image_io/xml/xml_element_rules.h>

namespace sony2fuji::hdr {
namespace {
[[noreturn]] void invalid() {
    throw Error(RenderStatus::ProcessingError, kHdrReasonMalformedAux,
        kHdrFieldSource, "Malformed image capture metadata");
}
struct Segment { uint8_t marker; const uint8_t* data; size_t size; };
std::vector<Segment> segments(const void* data,size_t size) {
    const auto* p=static_cast<const uint8_t*>(data);
    if (size<4 || p[0]!=255 || p[1]!=0xd8) invalid();
    std::vector<Segment> output;
    for (size_t at=2;at<size;) {
        if (p[at++]!=255) invalid();
        while (at<size && p[at]==255) ++at;
        if (at==size) invalid();
        const uint8_t marker=p[at++];
        if (marker==0xd9) return output;
        if (marker==0x01 || (marker>=0xd0 && marker<=0xd7)) continue;
        if (!marker || marker==0xd8 || size-at<2) invalid();
        const size_t length=size_t(p[at])*256+p[at+1];
        if (length<2 || length>size-at) invalid();
        output.push_back({marker,p+at+2,length-2});
        if (marker==0xda) return output;
        at+=length;
    }
    invalid();
}
bool starts(const Segment& s,const char* prefix,size_t length) {
    return s.size>=length && std::memcmp(s.data,prefix,length)==0;
}
struct Entry { uint16_t type; uint32_t count; std::vector<uint8_t> bytes; };
using Directory=std::map<uint16_t,Entry>;
const std::set<uint16_t> primaryCaptureTags{0x010e,0x010f,0x0110,0x0132,0x013b,0x8298};
const std::set<uint16_t> exifCaptureTags{0x829a,0x829d,0x8822,0x8827,0x8830,0x8831,0x8832,0x9000,0x9003,0x9004,
    0x9010,0x9011,0x9012,0x9201,0x9202,0x9203,0x9204,0x9205,0x9206,0x9207,0x9208,0x9209,0x920a,
    0x9286,0x9290,0x9291,0x9292,0xa20b,0xa215,0xa217,0xa402,0xa403,0xa404,0xa405,0xa406,
    0xa420,0xa430,0xa431,0xa432,0xa433,0xa434,0xa435};
struct TIFF {
    size_t size; bool little=false;
    bool rawSource=false;
    size_t copiedBytes=0;
    std::ifstream input;
    tiff::Reader container;
    Directory primary,exif,gps;
    tiff::Traversal traversal;
    TIFF(const void* bytes,size_t length,bool raw=false):size(length),rawSource(raw),container(bytes,length) {
        parse();
    }
    explicit TIFF(const std::filesystem::path& path):size(std::filesystem::file_size(path)),
        rawSource(true),input(path,std::ios::binary),container(input,size) {
        if (!input) invalid();
        parse();
    }
    void parse() {
        // 没有 EXIF 时保留默认值；非 RAW 的内嵌 EXIF 仅作方向、色彩兜底与拍摄信息提取，
        // 遇到残缺头或无关损坏目录时按可用前缀降级，不阻断有效像素与增益图的导入和导出。
        if (!size) return;
        if (size<8 || size>(rawSource ? 512ull*1024*1024 : 1024*1024)) {
            if (rawSource) invalid();
            return;
        }
        uint32_t first=0;
        if (!container.header(first)) {
            if (rawSource) invalid();
            return;
        }
        little=container.littleEndian();
        directory(first,&primary,0);
    }
    void directory(uint32_t offset,Directory* save,unsigned depth) {
        if (!offset || !save) return;
        tiff::Directory ifd;
        if (!traversal.open(container,offset,depth,ifd)) return;
        std::set<uint16_t> tags;
        container.entries(ifd,[&](const tiff::Entry& field) {
            const uint16_t tag=field.tag,type=field.type; const uint32_t n=field.count;
            // 只读取主图方向、色彩空间兜底、旧式 Apple MakerNote 及白名单拍摄标签；
            // 跳过缩略图链（ifd.next）、Interop/SubIFDs、重复标签与无关私有字段，避免
            // 手机固件或社交软件脱敏留下的无关元数据瑕疵拦截原本可正常解码的 HDR 照片。
            const bool capture = save==&primary ? primaryCaptureTags.count(tag)!=0 :
                save==&exif ? exifCaptureTags.count(tag)!=0 : save==&gps && tag<=31;
            const bool needed = capture ||
                (save==&primary && (tag==0x0112 || tag==0x8769 || tag==0x8825)) ||
                (save==&exif && (tag==0xa001 || (!rawSource && tag==0x927c)));
            if (!needed || !tags.insert(tag).second) return true;
            tiff::Payload payload;
            if (!container.payload(field,payload)) return true;
            const size_t length=payload.size,value=payload.offset;
            const uint64_t budget=rawSource ? 1024*1024 : 2*uint64_t(size);
            if ((rawSource && length>16384) || length>budget-copiedBytes) return true;
            copiedBytes+=size_t(length);
            if (save==&primary && (tag==0x8769 || tag==0x8825)) {
                if ((type==4 || type==13) && n && n<=32) {
                    auto* target=tag==0x8769 ? &exif : &gps;
                    for (uint32_t child=0;child<n;++child) {
                        uint64_t childOffset=0;
                        if (container.integer(value+size_t(child)*4,4,childOffset) &&
                            childOffset<=std::numeric_limits<uint32_t>::max()) {
                            directory(uint32_t(childOffset),target,depth+1);
                        }
                    }
                }
                return true;
            }
            Entry entry{type,n,std::vector<uint8_t>(size_t(length))};
            if (!container.read(value,entry.bytes.data(),size_t(length))) return true;
            if (!little && payload.width>1) {
                const size_t unit=(type==5 || type==10) ? 4 : payload.width;
                for (size_t byte=0;byte<entry.bytes.size();byte+=unit)
                    std::reverse(entry.bytes.begin()+byte,entry.bytes.begin()+byte+unit);
            }
            save->emplace(tag,std::move(entry));
            return true;
        });
    }
};
Entry number(uint32_t value,uint16_t type=4) {
    Entry result{type,1,{}};
    for (unsigned i=0;i<(type==3 ? 2u : 4u);++i) result.bytes.push_back(uint8_t(value>>(i*8)));
    return result;
}
void copyTags(const Directory& source,Directory& output,const std::set<uint16_t>& allowed) {
    for (const auto& [tag,entry]:source) if (allowed.count(tag)) {
        if (entry.bytes.size()>16384) continue;
        if (tag==0x9000 && entry.type==2) {
            // 部分安卓相机/EXIF 重写器将 4 字节 ExifVersion（如 "0230"）写成无 '\0' 的 ASCII。
            const size_t n=(!entry.bytes.empty() && entry.bytes.back()==0) ? entry.bytes.size()-1 : entry.bytes.size();
            if (n==4) output.emplace(tag,Entry{7,4,{entry.bytes.begin(),entry.bytes.begin()+4}});
            continue;
        }
        if (entry.type==2) {
            if (entry.bytes.empty()) continue;
            Entry sanitized=entry;
            if (sanitized.bytes.back()!=0) {
                if (sanitized.bytes.size()>=16384) continue;
                sanitized.bytes.push_back(0);
            }
            sanitized.count=uint32_t(sanitized.bytes.size());
            output.emplace(tag,std::move(sanitized));
            continue;
        }
        output.emplace(tag,entry);
    }
}
void put16(std::vector<uint8_t>& output,size_t at,uint16_t value) { output[at]=uint8_t(value); output[at+1]=uint8_t(value>>8); }
void put32(std::vector<uint8_t>& output,size_t at,uint32_t value) { for (int i=0;i<4;++i) output[at+i]=uint8_t(value>>(8*i)); }
void emit(std::vector<uint8_t>& output,size_t offset,const Directory& entries) {
    put16(output,offset,uint16_t(entries.size())); size_t at=offset+2;
    for (const auto& [tag,entry]:entries) {
        put16(output,at,tag); put16(output,at+2,entry.type); put32(output,at+4,entry.count);
        if (entry.bytes.size()<=4) std::copy(entry.bytes.begin(),entry.bytes.end(),output.begin()+at+8);
        else {
            if (output.size()&1) output.push_back(0);
            put32(output,at+8,uint32_t(output.size()));
            output.insert(output.end(),entry.bytes.begin(),entry.bytes.end());
        }
        at+=12;
    }
}
}

std::vector<uint8_t> jpegExif(const void* jpeg,size_t size) {
    for (const auto& s:segments(jpeg,size)) if (s.marker==0xe1 && starts(s,"Exif\0\0",6) && s.size>6) {
        tiff::Reader probe(s.data+6,s.size-6); uint32_t first=0;
        if (probe.header(first)) return {s.data+6,s.data+s.size};
    }
    return {};
}
uint32_t exifOrientation(const void* bytes,size_t size) {
    TIFF parsed(bytes,size); const auto found=parsed.primary.find(0x0112);
    if (found==parsed.primary.end()) return 1;
    const auto& e=found->second;
    if (e.count!=1 || (e.type!=1 && e.type!=3 && e.type!=4)) return 1;
    uint32_t value=0; for (size_t i=0;i<e.bytes.size();++i) value|=uint32_t(e.bytes[i])<<(8*i);
    return (value>=1 && value<=8) ? value : 1;
}
float appleHeadroom(const void* bytes,size_t size) {
    TIFF parsed(bytes,size); const auto found=parsed.exif.find(0x927c);
    if (found==parsed.exif.end()) invalid();
    const auto& note=found->second.bytes;
    if (note.size()<16 || std::memcmp(note.data(),"Apple iOS\0",10) || note[12]!='M' || note[13]!='M') invalid();
    auto u16=[&](size_t at) { if (at>note.size() || note.size()-at<2) invalid(); return uint16_t(note[at])<<8|note[at+1]; };
    auto u32=[&](size_t at) { if (at>note.size() || note.size()-at<4) invalid(); return uint32_t(note[at])<<24|uint32_t(note[at+1])<<16|uint32_t(note[at+2])<<8|note[at+3]; };
    const auto count=u16(14); if (count>4096 || size_t(count)*12>note.size()-16) invalid();
    double maker33=0,maker48=0; bool have33=false,have48=false;
    for (unsigned i=0;i<count;++i) {
        const size_t at=16+size_t(i)*12; const unsigned tag=u16(at);
        if (tag!=33 && tag!=48) continue;
        if (u16(at+2)!=10 || u32(at+4)!=1) invalid();
        const size_t offset=u32(at+8); const int32_t numerator=int32_t(u32(offset)),denominator=int32_t(u32(offset+4));
        if (!denominator) invalid(); const double value=double(numerator)/denominator;
        if (!std::isfinite(value)) invalid();
        if (tag==33) { if (have33) invalid(); maker33=value; have33=true; }
        else { if (have48) invalid(); maker48=value; have48=true; }
    }
    if (!have33 || !have48) invalid();
    const double stops=maker33<1 ? (maker48<=.01 ? -20*maker48+1.8 : -.101*maker48+1.601) :
        (maker48<=.01 ? -70*maker48+3 : -.303*maker48+2.303);
    const double headroom=std::exp2(std::max(stops,0.0));
    if (!std::isfinite(headroom) || headroom>std::numeric_limits<float>::max()) invalid();
    return float(headroom);
}
AppleGainMapMetadata appleGainMapMetadata(const void* bytes,size_t size) {
    using namespace photos_editing_formats::image_io;
    if (!bytes || !size || size>1024*1024) invalid();
    struct Handler : XmlHandler {
        struct Frame { std::string name,attribute,text; std::map<std::string,std::string> namespaces,attributes; bool children=false; };
        std::vector<Frame> frames; std::string version,headroom,auxiliary; std::map<std::string,std::string> tone; bool hasVersion=false,hasHeadroom=false;
        static std::string token(const XmlTokenContext& context) { std::string value; context.BuildTokenValue(&value); return value; }
        DataMatchResult StartElement(const XmlTokenContext& c) override {
            if (frames.size()>=64) invalid();
            Frame next; next.name=token(c);
            if (!frames.empty()) { next.namespaces=frames.back().namespaces; frames.back().children=true; }
            frames.push_back(std::move(next)); return c.GetResult();
        }
        DataMatchResult AttributeName(const XmlTokenContext& c) override { if (frames.empty()) invalid(); frames.back().attribute=token(c); return c.GetResult(); }
        DataMatchResult AttributeValue(const XmlTokenContext& c) override {
            if (frames.empty()) invalid(); auto& frame=frames.back(); auto value=token(c);
            if (value.size()<2) invalid(); value=value.substr(1,value.size()-2);
            if (!frame.attributes.emplace(frame.attribute,value).second || frame.attributes.size()>64) invalid();
            if (frame.attribute=="xmlns") frame.namespaces[""]=value;
            else if (frame.attribute.rfind("xmlns:",0)==0) frame.namespaces[frame.attribute.substr(6)]=value;
            return c.GetResult();
        }
        DataMatchResult ElementContent(const XmlTokenContext& c) override {
            if (!frames.empty()) frames.back().text+=token(c); return c.GetResult();
        }
        void property(const Frame& frame,const std::string& name,const std::string& text,bool attribute) {
            const auto colon=name.find(':');
            if (colon==std::string::npos && attribute) return;
            const auto prefix=colon==std::string::npos ? std::string{} : name.substr(0,colon);
            const auto local=colon==std::string::npos ? name : name.substr(colon+1);
            const auto ns=frame.namespaces.find(prefix);
            if (ns==frame.namespaces.end()) return;
            const bool apple=ns->second=="http://ns.apple.com/HDRGainMap/1.0/";
            const bool adobe=ns->second=="http://ns.adobe.com/hdr-gain-map/1.0/";
            const bool auxiliaryType=ns->second=="http://ns.apple.com/pixeldatainfo/1.0/" && local=="AuxiliaryImageType";
            if (!apple && !adobe && !auxiliaryType) return;
            if (!attribute && frame.children) return;
            if (apple && local=="HDRGainMapVersion") { if (hasVersion) invalid(); version=text; hasVersion=true; }
            else if (apple && local=="HDRGainMapHeadroom") { if (hasHeadroom) invalid(); headroom=text; hasHeadroom=true; }
            else if (adobe) { if (!tone.emplace(local,text).second) invalid(); }
            else if (auxiliaryType) { if (!auxiliary.empty()) invalid(); auxiliary=text; }
        }
        DataMatchResult FinishElement(const XmlTokenContext& c) override {
            if (frames.empty()) invalid(); const auto& frame=frames.back(); const auto end=token(c);
            if (!end.empty() && end!=frame.name) invalid();
            property(frame,frame.name,frame.text,false);
            for (const auto& [name,value]:frame.attributes) property(frame,name,value,true);
            frames.pop_back(); return c.GetResult();
        }
    } handler;
    std::string xml(static_cast<const char*>(bytes),size);
    // XMP packet wrapper 是 processing instruction，上游 XML reader 只接收根元素。
    size_t start=0,end=xml.size();
    while (start<end && std::isspace(static_cast<unsigned char>(xml[start]))) ++start;
    while (xml.compare(start,2,"<?")==0) {
        const auto close=xml.find("?>",start+2); if (close==std::string::npos) invalid(); start=close+2;
        while (start<end && std::isspace(static_cast<unsigned char>(xml[start]))) ++start;
    }
    while (end>start && std::isspace(static_cast<unsigned char>(xml[end-1]))) --end;
    if (end>=2 && xml.compare(end-2,2,"?>")==0) { const auto open=xml.rfind("<?",end-2); if (open==std::string::npos) invalid(); end=open; }
    MessageHandler messages; XmlReader reader(&handler,&messages);
    reader.StartParse(std::make_unique<XmlElementRule>()); reader.Parse(xml.substr(start,end-start)); reader.FinishParse();
    if (reader.HasErrors() || !handler.frames.empty()) invalid();
    auto numeric=[](const std::string& text) {
        std::istringstream input(text); input.imbue(std::locale::classic()); double number;
        if (!(input>>number) || !(input>>std::ws).eof() || !std::isfinite(number)) invalid(); return number;
    };
    AppleGainMapMetadata result;
    auto ratio=[&](double stops) {
        const double value=std::exp2(stops);
        if (!std::isfinite(value) || value<=0 || value>std::numeric_limits<float>::max()) invalid();
        return float(value);
    };
    if (handler.hasVersion) {
        if (numeric(handler.version)!=65536)
            throw Error(RenderStatus::Unsupported, kHdrReasonUnsupportedVersion, kHdrFieldSource, "Unsupported Apple gain-map version");
        if (handler.hasHeadroom) result.headroom=ratio(numeric(handler.headroom));
        if (result.headroom && result.headroom<1) invalid();
        return result;
    }
    // 旧式 Apple JPEG 使用 Adobe 元素，但仍须有真实的 Apple 辅助类型声明。
    if (handler.auxiliary!="urn:com:apple:photo:2020:aux:hdrgainmap") invalid();
    auto value=[&](const char* name) {const auto at=handler.tone.find(name);if(at==handler.tone.end())invalid();return numeric(at->second);};
    if (value("Version")!=1)
        throw Error(RenderStatus::Unsupported, kHdrReasonUnsupportedVersion, kHdrFieldSource, "Unsupported Apple tone-map version");
    if (value("BaseRenditionIsHDR")!=0 || value("BaseHeadroom")!=0) invalid();
    result.logarithmic=true;
    result.headroom=ratio(value("AlternateHeadroom"));result.minBoost=ratio(value("GainMapMin"));result.maxBoost=ratio(value("GainMapMax"));
    result.gamma=float(value("Gamma"));result.offsetSDR=float(value("OffsetSDR"));result.offsetHDR=float(value("OffsetHDR"));
    if (result.headroom<1 || result.minBoost>result.maxBoost || !std::isfinite(result.gamma) || result.gamma<=0 ||
        !std::isfinite(result.offsetSDR) || !std::isfinite(result.offsetHDR) || result.offsetSDR<0 || result.offsetHDR<0) invalid();
    return result;
}
float appleXMPHeadroom(const void* bytes,size_t size) {
    const auto description=appleGainMapMetadata(bytes,size);
    if (description.logarithmic)
        throw Error(RenderStatus::Unsupported, kHdrReasonUnsupportedProtocol, kHdrFieldSource, "Apple HEIF tone-map variant is unsupported");
    return description.headroom;
}

static std::vector<uint8_t> sanitizedCapture(const TIFF& parsed,uint32_t width,uint32_t height,
    bool includeLocation,bool includeSerialNumbers) {
    Directory primary,exif,gps;
    copyTags(parsed.primary,primary,primaryCaptureTags);
    copyTags(parsed.exif,exif,exifCaptureTags);
    if (!includeSerialNumbers) {
        exif.erase(0xa430);
        exif.erase(0xa431);
        exif.erase(0xa435);
    }
    if (includeLocation) {
        std::set<uint16_t> gpsTags; for (uint16_t tag=0;tag<=31;++tag) gpsTags.insert(tag);
        copyTags(parsed.gps,gps,gpsTags);
    }
    auto serialize=[&](Directory p,Directory x,const Directory& g) {
        p[0x0100]=number(width); p[0x0101]=number(height); p[0x0112]=number(1,3);
        p[0x0131]={2,7,{'R','a','w','L','a','b',0}};
        x[0xa002]=number(width); x[0xa003]=number(height); x[0xa001]=number(65535,3);
        p[0x8769]=number(0); if (!g.empty()) p[0x8825]=number(0); else p.erase(0x8825);
        const size_t exifOffset=8+2+p.size()*12+4, gpsOffset=exifOffset+2+x.size()*12+4;
        p[0x8769]=number(uint32_t(exifOffset));
        if (!g.empty()) p[0x8825]=number(uint32_t(gpsOffset));
        std::vector<uint8_t> output(gpsOffset+(g.empty() ? 0 : 2+g.size()*12+4),0);
        output[0]=output[1]='I'; put16(output,2,42); put32(output,4,8);
        emit(output,8,p); emit(output,exifOffset,x);
        if (!g.empty()) emit(output,gpsOffset,g);
        return output;
    };
    auto output=serialize(primary,exif,gps);
    if (output.size()>65527) {
        gps.clear(); exif.erase(0x9286); primary.erase(0x010e);
        output=serialize(primary,exif,gps);
    }
    if (output.size()>65527) {
        output=serialize({},{},{});
    }
    return output;
}
std::vector<uint8_t> sanitizedExif(const void* bytes,size_t size,uint32_t width,uint32_t height,
    bool includeLocation,bool includeSerialNumbers) {
    return sanitizedCapture(TIFF(bytes,size),width,height,includeLocation,includeSerialNumbers);
}
std::vector<uint8_t> sanitizedDNGExif(const std::filesystem::path& path,uint32_t width,uint32_t height,
    bool includeLocation,bool includeSerialNumbers) {
    return sanitizedCapture(TIFF(path),width,height,includeLocation,includeSerialNumbers);
}
std::vector<uint8_t> withJPEGExif(const void* jpeg,size_t size,const void* tiff,size_t tiffSize) {
    if (!tiff || !tiffSize || tiffSize>65527) invalid();
    tiff::Reader reader(tiff,tiffSize); uint32_t first=0;
    if (!reader.header(first)) invalid();
    for (const auto& s:segments(jpeg,size)) if (s.marker==0xe1 && starts(s,"Exif\0\0",6)) invalid();
    const auto* p=static_cast<const uint8_t*>(jpeg); const auto* t=static_cast<const uint8_t*>(tiff);
    const size_t length=tiffSize+8;
    std::vector<uint8_t> result{255,0xd8,255,0xe1,uint8_t(length>>8),uint8_t(length),'E','x','i','f',0,0};
    result.insert(result.end(),t,t+tiffSize); result.insert(result.end(),p+2,p+size); return result;
}
uint32_t jpegColorDescription(const void* jpeg,size_t size,bool allowExifSRGB) {
    std::map<unsigned,std::vector<uint8_t>> parts; unsigned total=0;
    for (const auto& s:segments(jpeg,size)) if (s.marker==0xe2 && starts(s,"ICC_PROFILE\0",12)) {
        if (s.size<14 || !s.data[12] || !s.data[13] || s.data[12]>s.data[13] ||
            (total && total!=s.data[13]) || parts.count(s.data[12])) invalid();
        total=s.data[13]; parts.emplace(s.data[12],std::vector<uint8_t>(s.data+14,s.data+s.size));
    }
    if (!total) {
        if (!allowExifSRGB) return kHdrColorUnknown;
        const auto bytes=jpegExif(jpeg,size);TIFF parsed(bytes.data(),bytes.size());
        const auto color=parsed.exif.find(0xa001);
        if (color!=parsed.exif.end() && (color->second.type==3 || color->second.type==4) && color->second.count==1) {
            uint32_t cs=0;
            for (size_t i=0;i<color->second.bytes.size();++i) cs|=uint32_t(color->second.bytes[i])<<(8*i);
            if (cs==1) return kHdrColorSrgb;
        }
        return kHdrColorUnknown;
    }
    if (parts.size()!=total) invalid();
    std::vector<uint8_t> icc;
    for (const auto& part:parts) { icc.insert(icc.end(),part.second.begin(),part.second.end()); if (icc.size()>1024*1024) invalid(); }
    return iccColorDescription(icc.data(),icc.size(),true);
}
uint32_t iccColorDescription(const void* icc,size_t size,bool requireSRGBTransfer) {
    if (!icc || size<132 || size>1024*1024) invalid();
    auto profile=cmsOpenProfileFromMem(icc,uint32_t(size));
    if (!profile) invalid();
    struct Close { cmsHPROFILE value; ~Close() { cmsCloseProfile(value); } } close{profile};
    if (cmsGetColorSpace(profile)!=cmsSigRgbData) invalid();
    if (requireSRGBTransfer) {
        // JPEG 的 Ultra HDR 路径固定使用 sRGB inverse transfer，不能只比较原色。
        for (auto tag : {cmsSigRedTRCTag,cmsSigGreenTRCTag,cmsSigBlueTRCTag}) {
            const auto* curve=static_cast<const cmsToneCurve*>(cmsReadTag(profile,tag));
            if (!curve) return kHdrColorUnknown;
            for (unsigned i=0;i<=1024;++i) {
                const float x=float(i)/1024;
                const float expected=x<=.04045f ? x/12.92f : std::pow((x+.055f)/1.055f,2.4f);
                const float actual=cmsEvalToneCurveFloat(curve,x);
                if (!std::isfinite(actual) || std::abs(actual-expected)>.0025f)
                    return kHdrColorUnknown;
            }
        }
    }
    const auto* r=static_cast<const cmsCIEXYZ*>(cmsReadTag(profile,cmsSigRedColorantTag));
    const auto* g=static_cast<const cmsCIEXYZ*>(cmsReadTag(profile,cmsSigGreenColorantTag));
    const auto* b=static_cast<const cmsCIEXYZ*>(cmsReadTag(profile,cmsSigBlueColorantTag));
    if (!r || !g || !b) return kHdrColorUnknown;
    const std::array<double,9> values={r->X,r->Y,r->Z,g->X,g->Y,g->Z,b->X,b->Y,b->Z};
    const std::array<std::array<double,9>,3> known={{{.436066,.222488,.013916,.385147,.716873,.097076,.143066,.060608,.714096},
        {.515102,.241182,-.001049,.291965,.692237,.041882,.157153,.066582,.784378},
        {.673459,.279033,-.001931,.165661,.675338,.029979,.125100,.045629,.797162}}};
    for (size_t gamut=0;gamut<known.size();++gamut) {
        bool same=true; for (size_t i=0;i<9;++i) same&=std::isfinite(values[i]) && std::abs(values[i]-known[gamut][i])<.003;
        if (same) return uint32_t(gamut)+kHdrColorSrgb;
    }
    return kHdrColorUnknown;
}
} // namespace sony2fuji::hdr
