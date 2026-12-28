#include "test_harness.h"
#include "codecs/hdr/hdr_jpeg.h"
#include "base/hdr_srgb_lut.h"
#include "codecs/hdr/jpeg_mpf.h"
#include "codecs/hdr/hdr_image.h"
#include "codecs/hdr/hdr_metadata.h"
#include "codecs/hdr/hdr_heif_color.h"
#include "codecs/hdr/hdr_heif.h"
#include "base/gpu_memory_budget.h"
#include <libheif/heif.h>
#include <lcms2.h>
#include <spng.h>
#include <memory>
#include <cstring>
#include <libheif/heif_items.h>
#include <ultrahdr/gainmapmetadata.h>
#include "sony2fuji/ffi/sony2fuji_hdr.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#ifndef _WIN32
#include <sys/stat.h>
#endif
#ifdef RAWLAB_HDR_TEST_APPLE_AUTHOR
std::vector<uint8_t> authorISOHEIF();
std::vector<uint8_t> authorAppleJPEG(const char* path);
#endif

namespace {
using rawlab::test::require;
template<class T> T init() { T value{}; value.version=1; value.struct_size=sizeof(value); return value; }
std::vector<uint8_t> read(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}
void write(const std::filesystem::path& path, const std::vector<uint8_t>& data) {
    std::ofstream output(path, std::ios::binary);
    output.write(reinterpret_cast<const char*>(data.data()), data.size());
    require(output.good(), "fixture write failed");
}
std::vector<uint8_t> nclxProfile(uint16_t primaries, uint16_t transfer) {
    const auto box=[](const char* type, std::vector<uint8_t> data) {
        const auto size=uint32_t(data.size()+8);
        std::vector<uint8_t> result{uint8_t(size>>24),uint8_t(size>>16),uint8_t(size>>8),uint8_t(size),
            uint8_t(type[0]),uint8_t(type[1]),uint8_t(type[2]),uint8_t(type[3])};
        result.insert(result.end(),data.begin(),data.end());return result;
    };
    auto properties=box("ipco",box("colr",{'n','c','l','x',uint8_t(primaries>>8),uint8_t(primaries),
        uint8_t(transfer>>8),uint8_t(transfer),0,0,128}));
    const auto associations=box("ipma",{0,0,0,0,0,0,0,1,0,1,1,1});
    properties.insert(properties.end(),associations.begin(),associations.end());
    auto meta=box("iprp",properties);meta.insert(meta.begin(),4,0);meta=box("meta",meta);
    return sony2fuji::hdr::heifItemRGBProfile(meta.data(),meta.size(),1);
}
void sdrNclxColors() {
    for (const auto primaries : {5,6,7}) for (const auto transfer : {1,4,5,6,7,8,13,14,15}) {
        const auto bytes=nclxProfile(primaries,transfer);
        const auto profile=cmsOpenProfileFromMem(bytes.data(),uint32_t(bytes.size()));
        const auto srgb=cmsCreate_sRGBProfile();
        require(profile && srgb,"SDR nclx profile creation failed");
        const auto transform=cmsCreateTransform(profile,TYPE_RGB_DBL,srgb,TYPE_RGB_DBL,INTENT_RELATIVE_COLORIMETRIC,0);
        require(transform!=nullptr,"SDR nclx must convert to display sRGB");
        const cmsCIExyY white{.3127,.3290,1};cmsCIEXYZ d65;cmsxyY2XYZ(&d65,&white);
        const auto expectedPrimaries= primaries==5 ?
            std::array<cmsCIExyY,3>{{{.64,.33,1},{.29,.60,1},{.15,.06,1}}} :
            std::array<cmsCIExyY,3>{{{.630,.340,1},{.310,.595,1},{.155,.070,1}}};
        const cmsTagSignature tags[]={cmsSigRedColorantTag,cmsSigGreenColorantTag,cmsSigBlueColorantTag};
        for (int channel=0;channel<3;++channel) {
            const auto xyz=static_cast<const cmsCIEXYZ*>(cmsReadTag(profile,tags[channel]));
            require(xyz!=nullptr,"SDR nclx has no colorant tag");
            cmsCIEXYZ adapted;cmsCIExyY xy;
            require(cmsAdaptToIlluminant(&adapted,cmsD50_XYZ(),&d65,xyz)!=0,"cannot restore nclx white point");
            cmsXYZ2xyY(&xy,&adapted);
            require(std::abs(xy.x-expectedPrimaries[channel].x)<.001 &&
                std::abs(xy.y-expectedPrimaries[channel].y)<.001,"SDR nclx primaries changed");
        }
        for (const double x : {.01,.04,.08,.081,.08145,.0912,.5,.9}) {
            const double input[]={x,x,x};double output[3];cmsDoTransform(transform,input,output,1);
            const double linear=transfer==13 ? (x<=.04045 ? x/12.92 : std::pow((x+.055)/1.055,2.4)) :
                transfer==8 ? x : transfer==4 ? std::pow(x,2.2) : transfer==5 ? std::pow(x,2.8) :
                transfer==7 ? (x<.0912 ? x/4 : std::pow((x+.1115)/1.1115,1/.45)) :
                transfer==15 ? (x<.08145 ? x/4.5 : std::pow((x+.0993)/1.0993,1/.45)) :
                (x<.081 ? x/4.5 : std::pow((x+.099)/1.099,1/.45));
            const auto expected=linear<=.0031308 ? linear*12.92 : 1.055*std::pow(linear,1/2.4)-.055;
            for (const auto value : output) require(std::abs(value-expected)<.002,"SDR nclx transfer differs from display sRGB");
        }
        cmsDeleteTransform(transform);cmsCloseProfile(profile);cmsCloseProfile(srgb);
    }
}
std::vector<uint8_t> amplifiedExif(size_t whole) {
    const size_t directory=2+4096*12+4, size=8+3*directory;
    std::vector<uint8_t> tiff(size,0);
    const auto put16=[&](size_t at,uint16_t value) { tiff[at]=uint8_t(value); tiff[at+1]=uint8_t(value>>8); };
    const auto put32=[&](size_t at,uint32_t value) { for (int i=0;i<4;++i) tiff[at+i]=uint8_t(value>>(8*i)); };
    tiff[0]=tiff[1]='I'; put16(2,42); put32(4,8);
    for (size_t index=0;index<3;++index) {
        const size_t offset=8+index*directory; put16(offset,4096);
        for (uint16_t i=0;i<4096;++i) {
            const size_t at=offset+2+size_t(i)*12;
            if (index==0 && i>=4094) {
                put16(at,i==4094 ? 0x8769 : 0x8825); put16(at+2,4); put32(at+4,1);
                put32(at+8,uint32_t(8+(i-4093)*directory)); continue;
            }
            put16(at,uint16_t(0x1000+i)); put16(at+2,7);
            put32(at+4,whole ? uint32_t(size) : 1); put32(at+8,0); whole-=whole!=0;
        }
    }
    return tiff;
}

void pngExport(const std::filesystem::path& root, const sony2fuji::HDRImagePair& image) {
    sony2fuji::HDRSdrExportConfig config; config.outputFormat=sony2fuji::kHdrSdrOutputPng;
    const auto target=root/"metadata-16bit.png";
#ifndef _WIN32
    const mode_t previousMask=::umask(0444);
    try { sony2fuji::hdr::exportSDR(image,config,target.u8string().c_str()); }
    catch (...) { ::umask(previousMask); throw; }
    ::umask(previousMask);
    std::filesystem::permissions(target,std::filesystem::perms::owner_read|std::filesystem::perms::owner_write);
#else
    sony2fuji::hdr::exportSDR(image,config,target.u8string().c_str());
#endif
    const auto bytes=read(target);
    const std::unique_ptr<spng_ctx,decltype(&spng_ctx_free)> decoder(spng_ctx_new(0),spng_ctx_free);
    require(decoder && spng_set_png_buffer(decoder.get(),bytes.data(),bytes.size())==0,"PNG decoder setup failed");
    spng_ihdr header{};
    require(spng_get_ihdr(decoder.get(),&header)==0 && header.width==uint32_t(image.sdr.width) &&
        header.height==uint32_t(image.sdr.height) && header.bit_depth==16 &&
        header.color_type==SPNG_COLOR_TYPE_TRUECOLOR,"SDR PNG must retain its 16-bit RGB canvas");
    std::vector<uint16_t> pixels(image.sdr.pixels.size()*3);
    require(spng_decode_image(decoder.get(),pixels.data(),pixels.size()*sizeof(uint16_t),SPNG_FMT_PNG,0)==0 &&
        spng_decode_chunks(decoder.get())==0,"SDR PNG pixel/chunk readback failed");
    const auto expectedExif=sony2fuji::hdr::sanitizedExif(nullptr,0,image.sdr.width,image.sdr.height);
    spng_exif exif{}; uint8_t intent=255;
    require(spng_get_exif(decoder.get(),&exif)==0 && exif.length==expectedExif.size() &&
        std::memcmp(exif.data,expectedExif.data(),expectedExif.size())==0,"SDR PNG EXIF did not roundtrip");
    require(spng_get_srgb(decoder.get(),&intent)==0 && intent==0,"SDR PNG lost its sRGB color interpretation");
    for (size_t i=0;i<image.sdr.pixels.size();++i) {
        const auto& rgb=image.sdr.pixels[i]; const float channels[]={rgb.r,rgb.g,rgb.b};
        for (size_t c=0;c<3;++c) {
            const float linear=std::clamp(channels[c],0.0f,1.0f);
            const float display=linear<=.0031308f ? 12.92f*linear : 1.055f*std::pow(linear,1/2.4f)-.055f;
            require(pixels[i*3+c]==uint16_t(std::lround(display*65535)),"SDR PNG changed sRGB-encoded 16-bit pixels");
        }
    }
    const auto blocked=root/"png-directory"; std::filesystem::create_directory(blocked);
    write(blocked/"keep",{'k','e','e','p'});
    try { sony2fuji::hdr::exportSDR(image,config,blocked.u8string().c_str()); require(false,"directory PNG output admitted"); }
    catch (const sony2fuji::hdr::Error& error) {
        require(error.status==sony2fuji::RenderStatus::OutputIoError && error.reason==SONY2FUJI_HDR_REASON_OUTPUT_IO,
            "PNG output failure lost its diagnostic");
    }
    require(read(blocked/"keep")==std::vector<uint8_t>({'k','e','e','p'}),"failed PNG export damaged destination");
    for (const auto& entry:std::filesystem::directory_iterator(root))
        require(entry.path().filename().u8string().find(".rawlab-")!=0,"PNG export leaked a staging file");
}

void metadataCompatibility(const std::filesystem::path& root) {
    for (bool little : {true, false}) {
        std::vector<uint8_t> bytes(26, 0);
        const auto put = [&](size_t at, uint64_t value, size_t width) {
            for (size_t i = 0; i < width; ++i)
                bytes.at(at + i) = uint8_t(value >> (8 * (little ? i : width - 1 - i)));
        };
        bytes[0] = bytes[1] = little ? 'I' : 'M';
        put(2, 42, 2); put(4, 8, 4); put(8, 1, 2);
        put(10, 0x0112, 2); put(12, 3, 2); put(14, 1, 4); put(18, 6, 2);
        require(sony2fuji::hdr::exifOrientation(bytes.data(), bytes.size()) == 6, "EXIF inline SHORT orientation byte order changed");
        put(18, 0, 4);
        put(12, 4, 2); put(18, 6, 4);
        require(sony2fuji::hdr::exifOrientation(bytes.data(), bytes.size()) == 6, "EXIF LONG orientation must be honored");
        put(18, 0, 4);
        require(sony2fuji::hdr::exifOrientation(bytes.data(), bytes.size()) == 1, "EXIF orientation 0 (UNDEFINED) must normalize to 1");
        put(18, 99, 4);
        require(sony2fuji::hdr::exifOrientation(bytes.data(), bytes.size()) == 1, "out-of-range EXIF orientation must fall back to 1");
        put(12, 1, 2); put(18, 0, 4); bytes[18] = 8;
        require(sony2fuji::hdr::exifOrientation(bytes.data(), bytes.size()) == 8, "EXIF BYTE orientation must be honored");

        put(12, 3, 2); put(18, 0, 4); put(18, 3, 2);
        put(22, 8, 4);
        require(sony2fuji::hdr::exifOrientation(bytes.data(), bytes.size()) == 3, "cyclic next IFD must be ignored without rejecting primary orientation");
        put(22, 0xffffffffu, 4);
        require(sony2fuji::hdr::exifOrientation(bytes.data(), bytes.size()) == 3, "dangling thumbnail next IFD must be ignored");
        put(22, 0, 4);
        put(10, 0x8769, 2); put(12, 4, 2); put(18, 8, 4);
        require(sony2fuji::hdr::exifOrientation(bytes.data(), bytes.size()) == 1, "cyclic ExifIFD pointer must be skipped safely");
        put(18, 0, 4);
        require(sony2fuji::hdr::exifOrientation(bytes.data(), bytes.size()) == 1, "EXIF null child remains tolerated");
        put(10, 0x1000, 2); put(12, 13, 2);
        require(sony2fuji::hdr::exifOrientation(bytes.data(), bytes.size()) == 1, "EXIF retains type-13 support");
        put(12, 7, 2); put(14, 0, 4);
        require(sony2fuji::hdr::exifOrientation(bytes.data(), bytes.size()) == 1, "EXIF zero-count unknown tag remains tolerated");

        bytes.resize(38, 0); put(8, 2, 2);
        put(10, 0x010f, 2); put(12, 2, 2); put(14, 4, 4);
        bytes[18] = 'C'; bytes[19] = 'a'; bytes[20] = 'm'; bytes[21] = 0;
        put(22, 0x1000, 2); put(24, 0, 2); put(26, 0xffffffff, 4); put(30, 0xffffffff, 4);
        put(34, 8, 4);
        require(sony2fuji::hdr::exifOrientation(bytes.data(), bytes.size()) == 1,
              "unrelated malformed entries and next IFD must not reject JPEG/HEIF EXIF");
        const auto path = root / (little ? "capture-le.dng" : "capture-be.dng");
        write(path, bytes);
        const auto sanitized = sony2fuji::hdr::sanitizedDNGExif(path, 640, 480);
        require(!sanitized.empty() && sony2fuji::hdr::exifOrientation(sanitized.data(), sanitized.size()) == 1,
              "RAW ignores unrelated malformed entries and its next offset");
        put(22, 0x010f, 2); put(24, 2, 2); put(26, 4, 4);
        bytes[30] = 'A'; bytes[31] = 'l'; bytes[32] = 't'; bytes[33] = 0;
        write(path, bytes);
        const auto deduped = sony2fuji::hdr::sanitizedDNGExif(path, 640, 480);
        const std::string cam = "Cam";
        require(std::search(deduped.begin(), deduped.end(), cam.begin(), cam.end()) != deduped.end(),
              "duplicate capture tags must retain the first valid entry instead of failing export");
        std::filesystem::remove(path);
    }
    require(sony2fuji::hdr::exifOrientation(nullptr, 0) == 1, "empty EXIF retains default orientation");
    const uint8_t noDirectory[] = {'I', 'I', 42, 0, 0, 0, 0, 0};
    require(sony2fuji::hdr::exifOrientation(noDirectory, sizeof(noDirectory)) == 1, "EXIF null first IFD remains tolerated");
    const uint8_t truncatedExif[] = {'B', 'A', 'D'};
    require(sony2fuji::hdr::exifOrientation(truncatedExif, sizeof(truncatedExif)) == 1, "corrupt non-RAW EXIF falls back to orientation 1");
}
struct MemoryBudgetScope {
    static inline uint64_t gAvailable = 0;
    static uint64_t provide() { return gAvailable; }
    explicit MemoryBudgetScope(uint64_t avail) {
        gAvailable = avail;
        sony2fuji::hdr::availableMemoryTestOverride = &provide;
    }
    ~MemoryBudgetScope() { sony2fuji::hdr::availableMemoryTestOverride = nullptr; }
};

using Rgb = std::array<int,3>;
using ChartRow = std::array<Rgb,4>;
// 与 fixtures/heif/generate-chart.py 的 PATCHES 一致，每格 32x32，按存储方向排列。
constexpr std::array<ChartRow,3> kHeifChart{{
    {{{16,16,16},{90,90,90},{170,170,170},{245,245,245}}},
    {{{200,40,40},{40,160,50},{40,60,200},{220,190,40}}},
    {{{120,60,150},{30,150,160},{230,150,120},{60,80,60}}},
}};

// 容器要求逆时针转 90 度：存储坐标 (x,y) 显示在 (y, 宽-1-x)。返回各色块中心的最大误差（8 位）。
int heifChartError(const sony2fuji::hdr::DecodedSDRImage& image,bool reversedRows=false) {
    const int cell=int(image.width)/3;
    const size_t bytes=image.bitsPerComponent==16 ? 8 : 4;
    int worst=0;
    for (int row=0;row<3;++row) for (int column=0;column<4;++column) {
        const int x=row*cell+cell/2, y=int(image.height)-1-(column*cell+cell/2);
        const auto* pixel=image.pixels.data()+(size_t(y)*image.width+x)*bytes;
        const auto& expected=kHeifChart[reversedRows ? 2-row : row][column];
        for (int channel=0;channel<3;++channel) {
            const int value=bytes==8 ? ((pixel[channel*2]|pixel[channel*2+1]<<8)+128)/257 : pixel[channel];
            worst=std::max(worst,std::abs(value-expected[channel]));
        }
    }
    return worst;
}

template<class F> void requireHeifRefusal(F&& decode,sony2fuji::RenderStatus status,const char* message) {
    try { decode(); }
    catch (const sony2fuji::hdr::Error& error) {
        require(error.status==status,(std::string(message)+": wrong status, "+error.what()).c_str());
        return;
    }
    require(false,message);
}

void cameraHeifChecks(const std::filesystem::path& root) {
    using namespace sony2fuji;
    using namespace sony2fuji::hdr;
    const auto fixtures=std::filesystem::path(TEST_FIXTURE_DIR)/"heif";
    const auto camera=(fixtures/"chart-422-10bit.heic").u8string();
    const auto plain=(fixtures/"chart-420-8bit.heic").u8string();

    const auto deep=decodeSDRHEIFFile(camera.c_str());
    require(deep.width==96 && deep.height==128 && deep.bitsPerComponent==16 && heifChartError(deep)<=2,
        "10-bit 4:2:2 camera HEIF must open upright in sRGB with 16-bit samples");
    const auto eight=decodeSDRHEIFFile(plain.c_str());
    require(eight.width==96 && eight.height==128 && eight.bitsPerComponent==8 && heifChartError(eight)<=3,
        "8-bit 4:2:0 HEIF must keep its pixels");

    SDRHEIFLimits limits;
    limits.reduceDepthAbove=96*128-1;
    const auto reduced=decodeSDRHEIFFile(camera.c_str(),nullptr,limits);
    require(reduced.bitsPerComponent==8 && reduced.pixels.size()==96u*128u*4u && heifChartError(reduced)<=2,
        "a photo above the 16-bit limit must open with 8-bit samples");
    for (size_t index=0;index<reduced.pixels.size();++index) {
        const uint32_t sample=uint32_t(deep.pixels[index*2])|uint32_t(deep.pixels[index*2+1])<<8;
        require(reduced.pixels[index]==(sample*255u+32767u)/65535u,"8-bit samples must be the rounded 16-bit samples");
    }
    limits.reduceDepthAbove=96*128;
    require(decodeSDRHEIFFile(camera.c_str(),nullptr,limits).bitsPerComponent==16,"the 16-bit limit itself is still allowed");
    {
        // 图卡每像素 16 位要 48 字节、8 位要 24 字节，预算是可用内存的 65%。
        const MemoryBudgetScope between(uint64_t(96*128*36/.65));
        require(decodeSDRHEIFFile(camera.c_str(),nullptr,limits).bitsPerComponent==8,"low memory must reduce the depth");
        requireHeifRefusal([&] { decodeSDRHEIFFile(camera.c_str()); },RenderStatus::OutOfMemory,
            "callers that ask for full depth are still refused");
    }
    {
        const MemoryBudgetScope scarce(uint64_t(96*128*12/.65));
        requireHeifRefusal([&] { decodeSDRHEIFFile(camera.c_str(),nullptr,limits); },RenderStatus::OutOfMemory,
            "too little memory for 8-bit samples must be refused");
    }
    limits.maxPixels=96*128-1;
    requireHeifRefusal([&] { decodeSDRHEIFFile(camera.c_str(),nullptr,limits); },RenderStatus::ProcessingError,
        "a photo above the pixel limit must be refused");
    requireHeifRefusal([&] { inspectSDRHEIFFile(camera.c_str(),limits); },RenderStatus::ProcessingError,
        "inspection must apply the pixel limit");

    for (const auto& path : {camera,plain}) {
        const auto info=inspectSDRHEIFFile(path.c_str());
        require(info.width==96 && info.height==128 && info.pixels.empty(),"inspection must give the upright size without pixels");
    }

    const auto exact=decodeSDRHEIFThumbnail(plain.c_str(),64);
    require(exact.width==48 && exact.height==64 && exact.bitsPerComponent==8 && heifChartError(exact,true)<=4,
        "a large enough embedded thumbnail must be used upright");
    const auto padded=decodeSDRHEIFThumbnail(camera.c_str(),48);
    require(padded.width==36 && padded.height==48 && padded.bitsPerComponent==8 && heifChartError(padded,true)<=4,
        "the padding of a camera thumbnail must be cropped away");
    const auto fromPrimary=decodeSDRHEIFThumbnail(camera.c_str(),49);
    require(fromPrimary.width==96 && fromPrimary.bitsPerComponent==8 && heifChartError(fromPrimary)<=2,
        "a too small embedded thumbnail must give way to the photo");
    auto unsupported=read(std::filesystem::u8path(camera));
    // 缩略图 item 的类型改成 jpeg，相当于相机附带、这里解不了的那一张。
    const std::array<uint8_t,8> item{0,21,0,0,'h','v','c','1'};
    const auto at=std::search(unsupported.begin(),unsupported.end(),item.begin(),item.end());
    require(at!=unsupported.end(),"thumbnail item is missing from the chart");
    std::copy_n("jpeg",4,at+4);
    const auto jpegThumbnail=root/"jpeg-thumbnail.heic";
    write(jpegThumbnail,unsupported);
    require(decodeSDRHEIFThumbnail(jpegThumbnail.u8string().c_str(),48).width==96,
        "an embedded thumbnail that cannot be decoded must give way to the photo");
    require(decodeSDRHEIFThumbnail((fixtures.parent_path()/"hdr"/"chart-iso-gainmap.heic").u8string().c_str(),64).width==128,
        "a gain-map photo must show its SDR image as thumbnail");

    for (const char* name : {"chart-pq.heic","chart-hlg.heic"}) {
        const auto hdrPath=(fixtures.parent_path()/"hdr"/name).u8string();
        requireHeifRefusal([&] { decodeSDRHEIFFile(hdrPath.c_str(),nullptr,SDRHEIFLimits{}); },RenderStatus::Unsupported,
            "PQ and HLG photos must stay with the HDR path");
        requireHeifRefusal([&] { inspectSDRHEIFFile(hdrPath.c_str()); },RenderStatus::Unsupported,
            "inspection must refuse PQ and HLG photos");
    }
    auto truncated=read(std::filesystem::u8path(camera));
    truncated.resize(truncated.size()/2);
    const auto broken=root/"truncated.heic";
    write(broken,truncated);
    requireHeifRefusal([&] { decodeSDRHEIFFile(broken.u8string().c_str()); },RenderStatus::ProcessingError,
        "a truncated photo must be refused");
}

void portableRasterStreamChecks(const std::filesystem::path& root, const char* realFixture) {
    namespace fs = std::filesystem;
    using BudgetScope = MemoryBudgetScope;
    const auto scratch = root / "portable-raster-scratch";
    fs::create_directories(scratch);
    sony2fuji_session* session = nullptr;
    require(sony2fuji_session_create(&session) == SONY2FUJI_STATUS_OK, "portable raster stream session failed");
    struct SessionGuard { sony2fuji_session* s; ~SessionGuard() { sony2fuji_session_destroy(s); } } sessionGuard{session};

    auto makeExifWithOrientation = [](uint16_t ori) {
        std::vector<uint8_t> tiff(26, 0);
        tiff[0] = 'I'; tiff[1] = 'I'; tiff[2] = 42; tiff[4] = 8;
        tiff[8] = 1;
        tiff[10] = 0x12; tiff[11] = 0x01;
        tiff[12] = 3;
        tiff[14] = 1;
        tiff[18] = uint8_t(ori & 0xFF); tiff[19] = uint8_t(ori >> 8);
        return tiff;
    };
    auto compareOutputs = [&](const fs::path& actualPath, const fs::path& expectedPath, const char* label, int maxAllowedDn, double maxAllowedEv) {
        const auto actual = sony2fuji::hdr::decodeFile(actualPath.u8string().c_str(), sony2fuji::HDRDecodeOptions{SONY2FUJI_INTENT_FINAL, 0});
        const auto expected = sony2fuji::hdr::decodeFile(expectedPath.u8string().c_str(), sony2fuji::HDRDecodeOptions{SONY2FUJI_INTENT_FINAL, 0});
        require(actual.pixels.hdr.width == expected.pixels.hdr.width &&
                actual.pixels.hdr.height == expected.pixels.hdr.height,
                std::string(label) + ": dimensions differed");
        int maxDn = 0;
        double maxEv = 0.0;
        for (size_t i = 0; i < expected.pixels.hdr.pixels.size(); ++i) {
            const auto& aS = actual.pixels.sdr.pixels[i];
            const auto& eS = expected.pixels.sdr.pixels[i];
            maxDn = std::max(maxDn, std::abs(int(sony2fuji::hdr::srgbToUInt8(aS.r)) - int(sony2fuji::hdr::srgbToUInt8(eS.r))));
            maxDn = std::max(maxDn, std::abs(int(sony2fuji::hdr::srgbToUInt8(aS.g)) - int(sony2fuji::hdr::srgbToUInt8(eS.g))));
            maxDn = std::max(maxDn, std::abs(int(sony2fuji::hdr::srgbToUInt8(aS.b)) - int(sony2fuji::hdr::srgbToUInt8(eS.b))));
            const auto& aH = actual.pixels.hdr.pixels[i];
            const auto& eH = expected.pixels.hdr.pixels[i];
            const double ay = 0.2126 * aH.r + 0.7152 * aH.g + 0.0722 * aH.b;
            const double ey = 0.2126 * eH.r + 0.7152 * eH.g + 0.0722 * eH.b;
            maxEv = std::max(maxEv, std::abs(std::log2(std::max(ay, 1e-4) / std::max(ey, 1e-4))));
        }
        std::cout << "Portable raster stream [" << label << "]: maxSdrDnDiff=" << maxDn << " maxHdrEvDiff=" << maxEv << '\n';
        require(maxDn <= maxAllowedDn && maxEv <= maxAllowedEv,
                std::string(label) + ": streamed pixels exceeded tolerance");
    };

    sony2fuji::HDRImagePair base;
    base.hdr = sony2fuji::ImageData(96, 64);
    base.sdr = sony2fuji::ImageData(96, 64);
    base.nativeWidth = 96;
    base.nativeHeight = 64;
    for (int y = 0; y < 64; ++y) for (int x = 0; x < 96; ++x) {
        const float r = 0.06f + 0.78f * float(x) / 95.0f;
        const float g = 0.04f + 0.70f * float(y) / 63.0f;
        const float b = 0.12f + 0.35f * float((x + y) % 31) / 30.0f;
        const float boost = 1.0f + 3.5f * float(x) / 95.0f;
        base.sdr.at(x, y) = {r, g, b};
        base.hdr.at(x, y) = {r * boost, g * (1.0f + 0.5f * (boost - 1.0f)), b * 1.4f};
    }

    auto gpuCfg = init<sony2fuji_gpu_config>();
    gpuCfg.mode = SONY2FUJI_GPU_OFF;
    require(sony2fuji_session_set_gpu_config(session, &gpuCfg) == SONY2FUJI_STATUS_OK, "portable raster stream CPU config failed");
    auto diag = init<sony2fuji_hdr_diagnostic_v1>();
    auto execOpts = init<sony2fuji_hdr_render_options_v1>();
    execOpts.intent = SONY2FUJI_INTENT_FINAL;
    const char* editJson = R"({"schema_version":16,"processing":{"family":"rawlab_hdr","version":9,"quality":"standard"},"edits":{"exposure":{"ev":0.2},"tone":{"contrast":1.08},"geometry":{"crop":{"x":0.05,"y":0.06,"width":0.85,"height":0.84}}}})";
    const char* neutralJson = R"({"schema_version":16,"processing":{"family":"rawlab_hdr","version":9,"quality":"standard"},"edits":{}})";

    for (uint16_t ori = 1; ori <= 8; ++ori) {
        const auto exif = makeExifWithOrientation(ori);
        const uint32_t baseColor = (ori % 2 == 0) ? SONY2FUJI_HDR_COLOR_DISPLAY_P3 : SONY2FUJI_HDR_COLOR_SRGB;
        const auto jpegBytes = sony2fuji::hdr::encodeJPEG(base, 95, baseColor,
            [&](const std::vector<uint8_t>& b) {
                return sony2fuji::hdr::withJPEGExif(b.data(), b.size(), exif.data(), exif.size());
            });
        const auto srcFile = root / ("ori-" + std::to_string(ori) + ".jpg");
        write(srcFile, jpegBytes);
        auto info = init<sony2fuji_hdr_source_info_v1>();
        require(sony2fuji_hdr_probe(srcFile.u8string().c_str(), &info, &diag) == SONY2FUJI_STATUS_OK &&
                info.orientation == ori, "oriented JPEG fixture probe failed");

        auto decOpts = init<sony2fuji_hdr_decode_options_v1>();
        decOpts.intent = SONY2FUJI_INTENT_FINAL;
        auto decoded = init<sony2fuji_hdr_image_pair_v1>();
        require(sony2fuji_hdr_decode(srcFile.u8string().c_str(), &decOpts, &decoded, &diag) == SONY2FUJI_STATUS_OK,
                "oriented JPEG reference decode failed");
        auto cfg = init<sony2fuji_hdr_export_config_v1>();
        cfg.jpeg_quality = 95;
        cfg.base_color = baseColor;
        cfg.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
        const auto srcStr = srcFile.u8string();
        cfg.metadata_source_path = srcStr.c_str();
        std::copy_n(info.source_sha256, 32, cfg.source_sha256);

        const auto refOut = root / ("ori-" + std::to_string(ori) + "-ref.jpg");
        const auto streamOut = root / ("ori-" + std::to_string(ori) + "-stream.jpg");
        {
            const auto decDirect = sony2fuji::hdr::decodeFile(srcStr.c_str(), sony2fuji::HDRDecodeOptions{SONY2FUJI_INTENT_FINAL, 0});
            sony2fuji::hdr::StreamSourcePin dbgPin;
            uint64_t dbgRev = 0;
            auto dbgRows = sony2fuji::hdr::openRasterRows(srcStr.c_str(), info.source_sha256, dbgPin, dbgRev);
            float maxHdrF = 0.0f, maxSdrF = 0.0f;
            std::vector<sony2fuji::RGB> buf(size_t(dbgRows.width) * dbgRows.height);
            for (bool h : {true, false}) {
                dbgRows.read(h, 0, dbgRows.height, buf.data());
                const auto& refImg = h ? decDirect.pixels.hdr : decDirect.pixels.sdr;
                for (size_t i = 0; i < buf.size(); ++i) {
                    const float d = std::max({std::abs(buf[i].r - refImg.pixels[i].r),
                                              std::abs(buf[i].g - refImg.pixels[i].g),
                                              std::abs(buf[i].b - refImg.pixels[i].b)});
                    if (h) maxHdrF = std::max(maxHdrF, d);
                    else maxSdrF = std::max(maxSdrF, d);
                }
            }
            dbgRows.finish();
            require(maxHdrF == 0.0f && maxSdrF == 0.0f,
                    "openRasterRows drifted from decodeFile on ori=" + std::to_string(ori));
        }
        require(sony2fuji_hdr_render_export_jpeg_json(session, &decoded, &execOpts, editJson, &cfg,
                refOut.u8string().c_str(), nullptr, &diag) == SONY2FUJI_STATUS_OK,
                "oriented JPEG reference export failed");
        sony2fuji_hdr_release_pair(&decoded);

        auto res = init<sony2fuji_hdr_stream_result_v1>();
        sony2fuji::hdr::resetSourceHashPassCount();
        require(sony2fuji_hdr_export_raster_stream_json(session, srcStr.c_str(), &execOpts, editJson, &cfg, 1,
                scratch.u8string().c_str(), streamOut.u8string().c_str(), &res, &diag) == SONY2FUJI_STATUS_OK,
                "portable oriented JPEG raster stream failed");
        require(sony2fuji::hdr::sourceHashPassCount() == 1, "portable raster stream hashed source more than once");
        require(fs::is_empty(scratch), "portable raster stream left scratch files");
        require(read(streamOut) == read(refOut),
                "portable oriented JPEG raster stream was not byte-identical to reference (ori=" + std::to_string(ori) + ")");
        compareOutputs(streamOut, refOut, ("JPEG ori=" + std::to_string(ori)).c_str(), 0, 0.0);

        if (ori == 1) {
            auto badCfg = cfg;
            badCfg.source_sha256[0] ^= 0xff;
            const auto guardOut = root / "ori-1-guard.jpg";
            require(sony2fuji_hdr_export_raster_stream_json(session, srcStr.c_str(), &execOpts, editJson, &badCfg, 1,
                    scratch.u8string().c_str(), guardOut.u8string().c_str(), &res, &diag) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
                    diag.reason == SONY2FUJI_HDR_REASON_SOURCE_CHANGED && !fs::exists(guardOut) && fs::is_empty(scratch),
                    "portable raster stream failed to reject SHA mismatch");

            require(sony2fuji_hdr_export_raster_stream_json(session, srcStr.c_str(), &execOpts, editJson, &cfg, 1,
                    scratch.u8string().c_str(), srcStr.c_str(), &res, &diag) == SONY2FUJI_STATUS_INVALID_ARGUMENT &&
                    diag.reason == SONY2FUJI_HDR_REASON_SAME_FILE && fs::is_empty(scratch),
                    "portable raster stream failed to reject same-file overwrite");

            auto forceCfg = init<sony2fuji_gpu_config>();
            forceCfg.mode = SONY2FUJI_GPU_FORCE;
            require(sony2fuji_session_set_gpu_config(session, &forceCfg) == SONY2FUJI_STATUS_OK, "Force GPU config failed");
            require(sony2fuji_hdr_export_raster_stream_json(session, srcStr.c_str(), &execOpts, editJson, &cfg, 1,
                    scratch.u8string().c_str(), guardOut.u8string().c_str(), &res, &diag) == SONY2FUJI_STATUS_UNSUPPORTED &&
                    diag.reason == SONY2FUJI_HDR_REASON_UNSUPPORTED_GPU && !fs::exists(guardOut) && fs::is_empty(scratch),
                    "portable raster stream must reject Force GPU rather than silently running CPU");
            require(sony2fuji_session_set_gpu_config(session, &gpuCfg) == SONY2FUJI_STATUS_OK, "restore CPU GPU config failed");

            auto cancelAlways = [](void*) -> int { return 1; };
            require(sony2fuji_session_set_cancellation_callback(session, cancelAlways, nullptr) == SONY2FUJI_STATUS_OK,
                    "set cancellation callback failed");
            require(sony2fuji_hdr_export_raster_stream_json(session, srcStr.c_str(), &execOpts, editJson, &cfg, 1,
                    scratch.u8string().c_str(), guardOut.u8string().c_str(), &res, &diag) == SONY2FUJI_STATUS_CANCELLED &&
                    !fs::exists(guardOut) && fs::is_empty(scratch),
                    "portable raster stream cancellation left output or scratch behind");
            require(sony2fuji_session_set_cancellation_callback(session, nullptr, nullptr) == SONY2FUJI_STATUS_OK,
                    "clear cancellation callback failed");
        }
    }

    {
        const auto legacyPath = (fs::path(TEST_FIXTURE_DIR) / "hdr/apple-legacy-macos26.jpg").u8string();
        auto lInfo = init<sony2fuji_hdr_source_info_v1>();
        require(sony2fuji_hdr_probe(legacyPath.c_str(), &lInfo, &diag) == SONY2FUJI_STATUS_OK &&
                lInfo.protocol == SONY2FUJI_HDR_PROTOCOL_APPLE,
                "Apple legacy JPEG stream probe failed");
        auto decOpts = init<sony2fuji_hdr_decode_options_v1>();
        decOpts.intent = SONY2FUJI_INTENT_FINAL;
        auto decoded = init<sony2fuji_hdr_image_pair_v1>();
        require(sony2fuji_hdr_decode(legacyPath.c_str(), &decOpts, &decoded, &diag) == SONY2FUJI_STATUS_OK,
                "Apple legacy JPEG ref decode failed");
        auto cfg = init<sony2fuji_hdr_export_config_v1>();
        cfg.jpeg_quality = 95;
        cfg.base_color = SONY2FUJI_HDR_COLOR_SRGB;
        cfg.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
        cfg.metadata_source_path = legacyPath.c_str();
        std::copy_n(lInfo.source_sha256, 32, cfg.source_sha256);
        const auto refOut = root / "apple-legacy-ref.jpg";
        const auto streamOut = root / "apple-legacy-stream.jpg";
        require(sony2fuji_hdr_render_export_jpeg_json(session, &decoded, &execOpts, editJson, &cfg,
                refOut.u8string().c_str(), nullptr, &diag) == SONY2FUJI_STATUS_OK,
                "Apple legacy JPEG ref export failed");
        sony2fuji_hdr_release_pair(&decoded);
        auto res = init<sony2fuji_hdr_stream_result_v1>();
        require(sony2fuji_hdr_export_raster_stream_json(session, legacyPath.c_str(), &execOpts, editJson, &cfg, 1,
                scratch.u8string().c_str(), streamOut.u8string().c_str(), &res, &diag) == SONY2FUJI_STATUS_OK,
                "portable Apple legacy JPEG raster stream failed");
        require(read(streamOut) == read(refOut),
                "portable Apple legacy JPEG raster stream was not byte-identical to reference");
        compareOutputs(streamOut, refOut, "Apple legacy JPEG", 0, 0.0);
    }

    if (realFixture && *realFixture) {
        auto rInfo = init<sony2fuji_hdr_source_info_v1>();
        if (sony2fuji_hdr_probe(realFixture, &rInfo, &diag) == SONY2FUJI_STATUS_OK) {
            auto decOpts = init<sony2fuji_hdr_decode_options_v1>();
            decOpts.intent = SONY2FUJI_INTENT_FINAL;
            auto decoded = init<sony2fuji_hdr_image_pair_v1>();
            require(sony2fuji_hdr_decode(realFixture, &decOpts, &decoded, &diag) == SONY2FUJI_STATUS_OK, "real fixture decode failed");
            auto cfg = init<sony2fuji_hdr_export_config_v1>();
            cfg.jpeg_quality = 92;
            cfg.base_color = SONY2FUJI_HDR_COLOR_SRGB;
            cfg.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
            cfg.metadata_source_path = realFixture;
            std::copy_n(rInfo.source_sha256, 32, cfg.source_sha256);
            auto resizeExec = execOpts;
            resizeExec.long_edge = 512;
            const auto refOut = root / "real-ref.jpg";
            const auto streamOut = root / "real-stream.jpg";
            require(sony2fuji_hdr_render_export_jpeg_json(session, &decoded, &resizeExec, neutralJson, &cfg,
                    refOut.u8string().c_str(), nullptr, &diag) == SONY2FUJI_STATUS_OK, "real fixture ref export failed");
            sony2fuji_hdr_release_pair(&decoded);
            auto res = init<sony2fuji_hdr_stream_result_v1>();
            require(sony2fuji_hdr_export_raster_stream_json(session, realFixture, &resizeExec, neutralJson, &cfg, 1,
                    scratch.u8string().c_str(), streamOut.u8string().c_str(), &res, &diag) == SONY2FUJI_STATUS_OK,
                    "real fixture portable raster stream failed");
            compareOutputs(streamOut, refOut, "real fixture", 2, 0.04);
        }
    }
#ifdef RAWLAB_HDR_TEST_APPLE_AUTHOR
    {
        const auto isoHeif = root / "stream-iso.heic";
        write(isoHeif, authorISOHEIF());
        auto hInfo = init<sony2fuji_hdr_source_info_v1>();
        require(sony2fuji_hdr_probe(isoHeif.u8string().c_str(), &hInfo, &diag) == SONY2FUJI_STATUS_OK, "ISO HEIF stream probe failed");
        auto decOpts = init<sony2fuji_hdr_decode_options_v1>();
        decOpts.intent = SONY2FUJI_INTENT_FINAL;
        auto decoded = init<sony2fuji_hdr_image_pair_v1>();
        require(sony2fuji_hdr_decode(isoHeif.u8string().c_str(), &decOpts, &decoded, &diag) == SONY2FUJI_STATUS_OK, "ISO HEIF ref decode failed");
        auto cfg = init<sony2fuji_hdr_export_config_v1>();
        cfg.jpeg_quality = 95;
        cfg.base_color = SONY2FUJI_HDR_COLOR_DISPLAY_P3;
        cfg.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
        const auto heifStr = isoHeif.u8string();
        cfg.metadata_source_path = heifStr.c_str();
        std::copy_n(hInfo.source_sha256, 32, cfg.source_sha256);
        const auto refOut = root / "heif-ref.jpg";
        const auto streamOut = root / "heif-stream.jpg";
        require(sony2fuji_hdr_render_export_jpeg_json(session, &decoded, &execOpts, editJson, &cfg,
                refOut.u8string().c_str(), nullptr, &diag) == SONY2FUJI_STATUS_OK, "ISO HEIF ref export failed");
        sony2fuji_hdr_release_pair(&decoded);
        auto res = init<sony2fuji_hdr_stream_result_v1>();
        require(sony2fuji_hdr_export_raster_stream_json(session, heifStr.c_str(), &execOpts, editJson, &cfg, 1,
                scratch.u8string().c_str(), streamOut.u8string().c_str(), &res, &diag) == SONY2FUJI_STATUS_OK,
                "portable ISO HEIF raster stream failed");
        require(read(streamOut) == read(refOut), "portable ISO HEIF raster stream output was not byte-identical to reference");
        std::cout << "Portable raster stream [ISO HEIF]: BYTE-IDENTICAL (0 DN diff)\n";
    }
    if (realFixture && std::filesystem::path(realFixture).extension() == ".HEIC") {
        const auto appleJpg = root / "stream-apple.jpg";
        write(appleJpg, authorAppleJPEG(realFixture));
        auto aInfo = init<sony2fuji_hdr_source_info_v1>();
        require(sony2fuji_hdr_probe(appleJpg.u8string().c_str(), &aInfo, &diag) == SONY2FUJI_STATUS_OK, "Apple JPEG stream probe failed");
        auto decOpts = init<sony2fuji_hdr_decode_options_v1>();
        decOpts.intent = SONY2FUJI_INTENT_FINAL;
        auto decoded = init<sony2fuji_hdr_image_pair_v1>();
        require(sony2fuji_hdr_decode(appleJpg.u8string().c_str(), &decOpts, &decoded, &diag) == SONY2FUJI_STATUS_OK, "Apple JPEG ref decode failed");
        auto cfg = init<sony2fuji_hdr_export_config_v1>();
        cfg.jpeg_quality = 92;
        cfg.base_color = SONY2FUJI_HDR_COLOR_SRGB;
        cfg.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
        const auto appleStr = appleJpg.u8string();
        cfg.metadata_source_path = appleStr.c_str();
        std::copy_n(aInfo.source_sha256, 32, cfg.source_sha256);
        auto resizeExec = execOpts;
        resizeExec.long_edge = 512;
        const auto refOut = root / "apple-ref.jpg";
        const auto streamOut = root / "apple-stream.jpg";
        require(sony2fuji_hdr_render_export_jpeg_json(session, &decoded, &resizeExec, neutralJson, &cfg,
                refOut.u8string().c_str(), nullptr, &diag) == SONY2FUJI_STATUS_OK, "Apple JPEG ref export failed");
        sony2fuji_hdr_release_pair(&decoded);
        auto res = init<sony2fuji_hdr_stream_result_v1>();
        require(sony2fuji_hdr_export_raster_stream_json(session, appleStr.c_str(), &resizeExec, neutralJson, &cfg, 1,
                scratch.u8string().c_str(), streamOut.u8string().c_str(), &res, &diag) == SONY2FUJI_STATUS_OK,
                "portable Apple JPEG raster stream failed");
        compareOutputs(streamOut, refOut, "Apple JPEG", 2, 0.04);
    }
#endif

    sony2fuji::HDRImagePair big;
    big.hdr = sony2fuji::ImageData(4000, 3000);
    big.sdr = sony2fuji::ImageData(4000, 3000);
    big.nativeWidth = 4000;
    big.nativeHeight = 3000;
    for (int y = 0; y < 3000; ++y) {
        const float gy = 0.08f + 0.55f * float(y) / 2999.0f;
        auto* hr = big.hdr.pixels.data() + size_t(y) * 4000;
        auto* sr = big.sdr.pixels.data() + size_t(y) * 4000;
        for (int x = 0; x < 4000; ++x) {
            const float gx = 0.08f + 0.55f * float(x) / 3999.0f;
            sr[x] = {gx, gy, 0.18f};
            hr[x] = {gx * 2.4f, gy * 1.6f, 0.32f};
        }
    }
    const auto bigFile = root / "portable-12mp.jpg";
    write(bigFile, sony2fuji::hdr::encodeJPEG(big, 85, SONY2FUJI_HDR_COLOR_SRGB));
    big = {};
    auto bigInfo = init<sony2fuji_hdr_source_info_v1>();
    const auto bigStr = bigFile.u8string();
    require(sony2fuji_hdr_probe(bigStr.c_str(), &bigInfo, &diag) == SONY2FUJI_STATUS_OK, "12 MP portable probe failed");
    auto bigCfg = init<sony2fuji_hdr_export_config_v1>();
    bigCfg.jpeg_quality = 85;
    bigCfg.base_color = SONY2FUJI_HDR_COLOR_SRGB;
    bigCfg.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
    bigCfg.metadata_source_path = bigStr.c_str();
    std::copy_n(bigInfo.source_sha256, 32, bigCfg.source_sha256);

    const auto bigStreamOut = root / "portable-12mp-stream.jpg";
    auto bigRes = init<sony2fuji_hdr_stream_result_v1>();
    {
        BudgetScope tight(960ull << 20);
        auto decOpts = init<sony2fuji_hdr_decode_options_v1>();
        decOpts.intent = SONY2FUJI_INTENT_FINAL;
        auto bigPair = init<sony2fuji_hdr_image_pair_v1>();
        const auto decStatus = sony2fuji_hdr_decode(bigStr.c_str(), &decOpts, &bigPair, &diag);
        sony2fuji_hdr_release_pair(&bigPair);
        require(decStatus == SONY2FUJI_STATUS_OUT_OF_MEMORY && diag.reason == SONY2FUJI_HDR_REASON_OUT_OF_MEMORY,
                "12 MP portable in-memory decode did not reject under 960 MiB budget");
        const auto st = sony2fuji_hdr_export_raster_stream_json(session, bigStr.c_str(), &execOpts, neutralJson, &bigCfg, 1,
            scratch.u8string().c_str(), bigStreamOut.u8string().c_str(), &bigRes, &diag);
        require(st == SONY2FUJI_STATUS_OK && bigRes.width == 4000 && bigRes.height == 3000 && fs::is_empty(scratch),
                "12 MP portable raster stream did not succeed when in-memory decode rejected");
    }
    auto outInfo = init<sony2fuji_hdr_source_info_v1>();
    require(sony2fuji_hdr_probe(bigStreamOut.u8string().c_str(), &outInfo, &diag) == SONY2FUJI_STATUS_OK &&
            outInfo.width == 4000 && outInfo.height == 3000 && outInfo.content_headroom > 1.0f,
            "12 MP portable raster stream output failed probe");

    const auto bigOomOut = root / "portable-12mp-oom.jpg";
    {
        BudgetScope tiny(400ull << 20);
        const auto st = sony2fuji_hdr_export_raster_stream_json(session, bigStr.c_str(), &execOpts, neutralJson, &bigCfg, 1,
            scratch.u8string().c_str(), bigOomOut.u8string().c_str(), &bigRes, &diag);
        uint64_t needed = 0, avail = 0;
        const int hasShortfall = sony2fuji_hdr_get_last_memory_shortfall(&needed, &avail);
        require(st == SONY2FUJI_STATUS_OUT_OF_MEMORY && diag.reason == SONY2FUJI_HDR_REASON_OUT_OF_MEMORY &&
                hasShortfall == 1 && needed > avail && !fs::exists(bigOomOut) && fs::is_empty(scratch),
                "12 MP portable raster stream under 400 MiB did not return H2 OOM shortfall");
    }
    std::cout << "PASS portable raster stream (8 orientations, HEIF/JPEG parity, 12 MP OOM fallback, H2 OOM)\n";
}
}

int main(int argc, const char* argv[]) {
    const auto root=std::filesystem::temp_directory_path()/
        ("rawlab-portable-hdr-"+std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(root);
    try {
        metadataCompatibility(root);
        sdrNclxColors();
        cameraHeifChecks(root);
        {
            const auto single=amplifiedExif(1);
            require(sony2fuji::hdr::exifOrientation(single.data(),single.size())==1,"a single whole-block EXIF value stays within the budget");
            const auto amplified=amplifiedExif(3*4096);
            require(sony2fuji::hdr::exifOrientation(amplified.data(),amplified.size())==1,"amplified EXIF must remain bounded without crashing");
        }
        const std::string xmp="<x:xmpmeta xmlns:x=\"adobe:ns:meta/\" xmlns:g=\"http://ns.apple.com/HDRGainMap/1.0/\"><g:HDRGainMapVersion>65536</g:HDRGainMapVersion></x:xmpmeta>";
        require(sony2fuji::hdr::appleXMPHeadroom(xmp.data(),xmp.size())==0,"valid Apple gain-map metadata rejected");
        auto future=xmp; future.replace(future.find("65536"),5,"65537");
        try { sony2fuji::hdr::appleXMPHeadroom(future.data(),future.size()); require(false,"unknown Apple version admitted"); }
        catch (const sony2fuji::hdr::Error& error) { require(error.reason==SONY2FUJI_HDR_REASON_UNSUPPORTED_VERSION,"future Apple version has wrong diagnostic"); }
        sony2fuji::HDRImagePair synthetic;
        synthetic.hdr=sony2fuji::ImageData(64,32); synthetic.sdr=sony2fuji::ImageData(64,32);
        for (int y=0;y<32;++y) for (int x=0;x<64;++x) {
            const float gain=1+float(x)/16;
            synthetic.sdr.at(x,y)={.18f,.4f,.6f};
            synthetic.hdr.at(x,y)={.18f*gain,.4f*gain,.6f*gain};
        }
        pngExport(root,synthetic);
        for (const bool linear : {false,true}) {
            auto profile=cmsCreate_sRGBProfile();require(profile!=nullptr,"cannot create ICC fixture");
            if (linear) {
                auto curve=cmsBuildGamma(nullptr,1);
                for (auto tag : {cmsSigRedTRCTag,cmsSigGreenTRCTag,cmsSigBlueTRCTag})
                    require(cmsWriteTag(profile,tag,curve)!=0,"cannot write ICC fixture TRC");
                cmsFreeToneCurve(curve);
            }
            cmsUInt32Number count=0;cmsSaveProfileToMem(profile,nullptr,&count);
            std::vector<uint8_t> icc(count);cmsSaveProfileToMem(profile,icc.data(),&count);cmsCloseProfile(profile);
            const uint32_t length=count+16;
            std::vector<uint8_t> jpeg{255,0xd8,255,0xe2,uint8_t(length>>8),uint8_t(length),'I','C','C','_','P','R','O','F','I','L','E',0,1,1};
            jpeg.insert(jpeg.end(),icc.begin(),icc.end());jpeg.insert(jpeg.end(),{255,0xd9});
            require(sony2fuji::hdr::iccColorDescription(icc.data(),icc.size())==SONY2FUJI_HDR_COLOR_SRGB,"HEIF gamut detection rejects linear TRC");
            require(sony2fuji::hdr::jpegColorDescription(jpeg.data(),jpeg.size())==(linear ? SONY2FUJI_HDR_COLOR_UNKNOWN : SONY2FUJI_HDR_COLOR_SRGB),
                "JPEG admits non-sRGB TRC or rejects valid sRGB");
        }
        const auto source=root/"source.jpg", output=root/"output.jpg";
        write(source,sony2fuji::hdr::encodeJPEG(synthetic,98,SONY2FUJI_HDR_COLOR_SRGB));
        const auto path=source.u8string();
        auto info=init<sony2fuji_hdr_source_info_v1>(); auto diagnostic=init<sony2fuji_hdr_diagnostic_v1>();
        auto status=sony2fuji_hdr_probe(path.c_str(),&info,&diagnostic);
        if (status) std::cerr<<"probe status="<<status<<" reason="<<diagnostic.reason<<'\n';
        require(status==SONY2FUJI_STATUS_OK,"portable HDR probe must accept a valid gain-map JPEG");
        require(info.width==64 && info.height==32 && info.orientation==1 && info.content_headroom>2,
            "portable source metadata differs");
        require(info.protocol==SONY2FUJI_HDR_PROTOCOL_ISO_XMP,"export must retain both interoperable metadata forms");
        auto options=init<sony2fuji_hdr_decode_options_v1>(); options.intent=SONY2FUJI_INTENT_PREVIEW; options.long_edge=16;
        auto pair=init<sony2fuji_hdr_image_pair_v1>();
        require(sony2fuji_hdr_decode(path.c_str(),&options,&pair,&diagnostic)==SONY2FUJI_STATUS_OK,"bounded portable preview failed");
        require(pair.hdr.width==16 && pair.hdr.height==8 && pair.sdr.width==16 && pair.is_proxy &&
            pair.native_width==64 && pair.native_height==32,"preview size/provenance lost");
        const auto* s=static_cast<const float*>(pair.sdr.data);
        require(std::abs(s[0]-.18f)<.025f && std::abs(s[1]-.4f)<.025f,"SDR rendition must be the independently decoded base");
        auto config=init<sony2fuji_hdr_export_config_v1>(); config.jpeg_quality=95;
        config.base_color=SONY2FUJI_HDR_COLOR_SRGB; config.metadata_policy=SONY2FUJI_HDR_METADATA_ISO_XMP;
        require(sony2fuji_hdr_export_jpeg(&pair,&config,output.u8string().c_str(),&diagnostic)!=SONY2FUJI_STATUS_OK,
            "proxy export was admitted");
        sony2fuji_hdr_release_pair(&pair);
        options.intent=SONY2FUJI_INTENT_FINAL; options.long_edge=0;
        pair=init<sony2fuji_hdr_image_pair_v1>();
        require(sony2fuji_hdr_decode(path.c_str(),&options,&pair,&diagnostic)==SONY2FUJI_STATUS_OK,"portable FINAL failed");
        require(pair.hdr.width==64 && !pair.is_proxy,"FINAL resolution lost");
        const auto original=read(source);
        require(sony2fuji_hdr_export_jpeg(&pair,&config,path.c_str(),&diagnostic)!=SONY2FUJI_STATUS_OK &&
            read(source)==original,"source overwrite protection failed");
        require(sony2fuji_hdr_export_jpeg(&pair,&config,output.u8string().c_str(),&diagnostic)==SONY2FUJI_STATUS_OK,
            "portable HDR export failed");
        config.jpeg_quality=0;
        require(sony2fuji_hdr_export_jpeg(&pair,&config,output.u8string().c_str(),&diagnostic)==SONY2FUJI_STATUS_OK,
            "zero JPEG quality must use the shared default 95");
        auto roundtrip=init<sony2fuji_hdr_source_info_v1>();
        require(sony2fuji_hdr_probe(output.u8string().c_str(),&roundtrip,&diagnostic)==SONY2FUJI_STATUS_OK &&
            roundtrip.width==64 && roundtrip.height==32,"portable exported gain map cannot be reopened");
        for (uint32_t format : {SONY2FUJI_OUTPUT_JPEG,SONY2FUJI_OUTPUT_PNG,SONY2FUJI_OUTPUT_DNG}) {
            auto sdr=init<sony2fuji_hdr_sdr_export_config_v1>(); sdr.output_format=format; sdr.quality=95;
            const auto destination=(root/("sdr-"+std::to_string(format))).u8string();
            require(sony2fuji_hdr_export_sdr(&pair,&sdr,destination.c_str(),&diagnostic)==SONY2FUJI_STATUS_OK,
                "portable SDR export failed");
            require(read(std::filesystem::u8path(destination)).size()>100,"SDR export is empty");
        }
        sony2fuji_hdr_release_pair(&pair);
        {
            sony2fuji::HDRImagePair colored;
            colored.hdr=sony2fuji::ImageData(64,32); colored.sdr=sony2fuji::ImageData(64,32);
            for (int y=0;y<32;++y) for (int x=0;x<64;++x) {
                colored.sdr.at(x,y)={.25f,.35f,.45f};
                colored.hdr.at(x,y)={.25f*(1.0f+3.0f*float(x)/63.0f),.35f*(1.0f+1.1f*float(x)/63.0f),.45f*1.05f};
            }
            const auto rawColored=sony2fuji::hdr::encodeJPEG(colored,95,SONY2FUJI_HDR_COLOR_DISPLAY_P3);
            std::vector<uint8_t> quirkyTiff(160,0);
            auto putBE16=[&](size_t at,uint16_t v){ quirkyTiff[at]=uint8_t(v>>8); quirkyTiff[at+1]=uint8_t(v); };
            auto putBE32=[&](size_t at,uint32_t v){
                quirkyTiff[at]=uint8_t(v>>24); quirkyTiff[at+1]=uint8_t(v>>16);
                quirkyTiff[at+2]=uint8_t(v>>8); quirkyTiff[at+3]=uint8_t(v);
            };
            quirkyTiff[0]=quirkyTiff[1]='M'; putBE16(2,42); putBE32(4,8);
            putBE16(8,4);
            putBE16(10,0x010f); putBE16(12,2); putBE32(14,7); putBE32(18,130);
            putBE16(22,0x0112); putBE16(24,4); putBE32(26,1); putBE32(30,0);
            putBE16(34,0x8769); putBE16(36,4); putBE32(38,1); putBE32(42,64);
            putBE16(46,0x9999); putBE16(48,0); putBE32(50,0xffffffffu); putBE32(54,0xffffffffu);
            putBE32(58,1);
            putBE16(64,4);
            putBE16(66,0x9000); putBE16(68,2); putBE32(70,4);
            quirkyTiff[74]='0'; quirkyTiff[75]='2'; quirkyTiff[76]='3'; quirkyTiff[77]='0';
            putBE16(78,0x9010); putBE16(80,2); putBE32(82,6); putBE32(86,140);
            putBE16(90,0xa001); putBE16(92,3); putBE32(94,1); putBE16(98,65535);
            putBE16(102,0xa001); putBE16(104,3); putBE32(106,1); putBE16(110,65535);
            putBE32(114,1);
            std::memcpy(quirkyTiff.data()+130,"Xiaomi",7);
            std::memcpy(quirkyTiff.data()+140,"+08:00",6);

            const auto baseNoExif=sony2fuji::hdr::jpegBase(rawColored.data(),rawColored.size());
            auto baseWithExif=sony2fuji::hdr::withJPEGExif(baseNoExif.data(),baseNoExif.size(),quirkyTiff.data(),quirkyTiff.size());
            const std::vector<uint8_t> extraApp1{0xff,0xe1,0x00,0x08,'E','x','i','f',0x00,0x00};
            baseWithExif.insert(baseWithExif.begin()+2+2+(size_t(quirkyTiff.size())+8),extraApp1.begin(),extraApp1.end());
            const auto phoneBytes=sony2fuji::hdr::replaceJPEGBase(rawColored.data(),rawColored.size(),baseWithExif.data(),baseWithExif.size());
            const auto phoneFile=root/"phone-quirks.jpg";
            write(phoneFile,phoneBytes);

            auto phoneInfo=init<sony2fuji_hdr_source_info_v1>();
            require(sony2fuji_hdr_probe(phoneFile.u8string().c_str(),&phoneInfo,&diagnostic)==SONY2FUJI_STATUS_OK &&
                phoneInfo.orientation==1 && phoneInfo.color_description==SONY2FUJI_HDR_COLOR_DISPLAY_P3,
                "quirky phone HDR JPEG probe failed");
            auto phonePair=init<sony2fuji_hdr_image_pair_v1>();
            options.intent=SONY2FUJI_INTENT_FINAL; options.long_edge=0;
            require(sony2fuji_hdr_decode(phoneFile.u8string().c_str(),&options,&phonePair,&diagnostic)==SONY2FUJI_STATUS_OK,
                "quirky phone HDR JPEG decode failed");
            auto phoneExportCfg=init<sony2fuji_hdr_export_config_v1>();
            phoneExportCfg.jpeg_quality=92;
            phoneExportCfg.base_color=SONY2FUJI_HDR_COLOR_DISPLAY_P3;
            phoneExportCfg.metadata_policy=SONY2FUJI_HDR_METADATA_ISO_XMP;
            const auto phonePathStr=phoneFile.u8string();
            phoneExportCfg.metadata_source_path=phonePathStr.c_str();
            std::copy_n(phoneInfo.source_sha256,32,phoneExportCfg.source_sha256);
            const auto phoneHdrOut=root/"phone-quirks-out-hdr.jpg";
            require(sony2fuji_hdr_export_jpeg(&phonePair,&phoneExportCfg,phoneHdrOut.u8string().c_str(),&diagnostic)==SONY2FUJI_STATUS_OK,
                "quirky phone HDR JPEG export with metadata failed");
            const auto exportedHdrBytes=read(phoneHdrOut);
            const auto exportedExif=sony2fuji::hdr::jpegExif(exportedHdrBytes.data(),exportedHdrBytes.size());
            const std::string tzNull("+08:00",7);
            const std::string verBytes="0230";
            require(std::search(exportedExif.begin(),exportedExif.end(),verBytes.begin(),verBytes.end())!=exportedExif.end() &&
                std::search(exportedExif.begin(),exportedExif.end(),tzNull.begin(),tzNull.end())!=exportedExif.end(),
                "sanitized EXIF lost ExifVersion or NUL-terminated OffsetTime");
            auto reProbed=init<sony2fuji_hdr_source_info_v1>();
            require(sony2fuji_hdr_probe(phoneHdrOut.u8string().c_str(),&reProbed,&diagnostic)==SONY2FUJI_STATUS_OK,
                "colored-highlight exported HDR JPEG could not be re-probed");

            auto phoneSdrCfg=init<sony2fuji_hdr_sdr_export_config_v1>();
            phoneSdrCfg.output_format=SONY2FUJI_OUTPUT_JPEG; phoneSdrCfg.quality=92;
            phoneSdrCfg.metadata_source_path=phonePathStr.c_str();
            std::copy_n(phoneInfo.source_sha256,32,phoneSdrCfg.source_sha256);
            const auto phoneSdrOut=root/"phone-quirks-out-sdr.jpg";
            require(sony2fuji_hdr_export_sdr(&phonePair,&phoneSdrCfg,phoneSdrOut.u8string().c_str(),&diagnostic)==SONY2FUJI_STATUS_OK,
                "quirky phone SDR export with metadata failed");
            sony2fuji_hdr_release_pair(&phonePair);

            std::vector<uint8_t> privTiff(260, 0);
            privTiff[0]=privTiff[1]='M';
            auto pBE16=[&](size_t at,uint16_t v){ privTiff[at]=uint8_t(v>>8); privTiff[at+1]=uint8_t(v); };
            auto pBE32=[&](size_t at,uint32_t v){
                privTiff[at]=uint8_t(v>>24); privTiff[at+1]=uint8_t(v>>16);
                privTiff[at+2]=uint8_t(v>>8); privTiff[at+3]=uint8_t(v);
            };
            pBE16(2,42); pBE32(4,8);
            pBE16(8,3);
            pBE16(10,0x010f); pBE16(12,2); pBE32(14,5); pBE32(18,190);
            pBE16(22,0x8769); pBE16(24,4); pBE32(26,1); pBE32(30,60);
            pBE16(34,0x8825); pBE16(36,4); pBE32(38,1); pBE32(42,130);
            pBE32(46,0);
            pBE16(60,3);
            pBE16(62,0xa430); pBE16(64,2); pBE32(66,10); pBE32(70,196);
            pBE16(74,0xa431); pBE16(76,2); pBE32(78,10); pBE32(82,208);
            pBE16(86,0xa435); pBE16(88,2); pBE32(90,10); pBE32(94,220);
            pBE32(98,0);
            pBE16(130,2);
            pBE16(132,0x0001); pBE16(134,2); pBE32(136,2); privTiff[140]='N'; privTiff[141]=0;
            pBE16(144,0x0002); pBE16(146,5); pBE32(148,3); pBE32(152,232);
            pBE32(156,0);
            std::memcpy(privTiff.data()+190,"Sony",5);
            std::memcpy(privTiff.data()+196,"HDR-OWNER",10);
            std::memcpy(privTiff.data()+208,"HDR-BODYS",10);
            std::memcpy(privTiff.data()+220,"HDR-LENSS",10);
            pBE32(232,12); pBE32(236,1);

            const auto privBase = sony2fuji::hdr::jpegBase(rawColored.data(), rawColored.size());
            const auto privBaseExif = sony2fuji::hdr::withJPEGExif(privBase.data(), privBase.size(), privTiff.data(), privTiff.size());
            const auto privJpg = sony2fuji::hdr::replaceJPEGBase(rawColored.data(), rawColored.size(), privBaseExif.data(), privBaseExif.size());
            const auto privSrcFile = root / "hdr-privacy-src.jpg";
            write(privSrcFile, privJpg);
            auto privInfo = init<sony2fuji_hdr_source_info_v1>();
            require(sony2fuji_hdr_probe(privSrcFile.u8string().c_str(), &privInfo, &diagnostic) == SONY2FUJI_STATUS_OK,
                    "HDR privacy fixture probe failed");
            auto privPair = init<sony2fuji_hdr_image_pair_v1>();
            options.intent = SONY2FUJI_INTENT_FINAL; options.long_edge = 0;
            require(sony2fuji_hdr_decode(privSrcFile.u8string().c_str(), &options, &privPair, &diagnostic) == SONY2FUJI_STATUS_OK,
                    "HDR privacy fixture decode failed");
            const auto containsBytes = [](const std::vector<uint8_t>& hay, const std::string& needle) {
                return std::search(hay.begin(), hay.end(), needle.begin(), needle.end()) != hay.end();
            };
            const auto hasGpsMarker = [](const std::vector<uint8_t>& exif) {
                for (size_t i = 0; i + 1 < exif.size(); ++i) {
                    if ((exif[i] == 0x88 && exif[i + 1] == 0x25) || (exif[i] == 0x25 && exif[i + 1] == 0x88)) return true;
                }
                return false;
            };
            for (bool incLoc : {false, true}) {
                for (bool incSer : {false, true}) {
                    uint32_t pol = SONY2FUJI_HDR_METADATA_ISO_XMP;
                    if (incLoc) pol |= SONY2FUJI_HDR_METADATA_INCLUDE_LOCATION;
                    if (incSer) pol |= SONY2FUJI_HDR_METADATA_INCLUDE_SERIAL_NUMBERS;
                    auto hdrCfg = init<sony2fuji_hdr_export_config_v1>();
                    hdrCfg.jpeg_quality = 92;
                    hdrCfg.base_color = SONY2FUJI_HDR_COLOR_DISPLAY_P3;
                    hdrCfg.metadata_policy = pol;
                    const auto privSrcStr = privSrcFile.u8string();
                    hdrCfg.metadata_source_path = privSrcStr.c_str();
                    std::copy_n(privInfo.source_sha256, 32, hdrCfg.source_sha256);
                    const auto outHdr = root / ("hdr-priv-" + std::to_string(int(incLoc)) + "-" + std::to_string(int(incSer)) + ".jpg");
                    require(sony2fuji_hdr_export_jpeg(&privPair, &hdrCfg, outHdr.u8string().c_str(), &diagnostic) == SONY2FUJI_STATUS_OK,
                            "HDR JPEG privacy export failed");
                    const auto outHdrBytes = read(outHdr);
                    const auto outHdrExif = sony2fuji::hdr::jpegExif(outHdrBytes.data(), outHdrBytes.size());
                    require(hasGpsMarker(outHdrExif) == incLoc, "HDR JPEG GPS privacy mismatch");
                    require(containsBytes(outHdrExif, "HDR-BODYS") == incSer &&
                            containsBytes(outHdrExif, "HDR-LENSS") == incSer &&
                            containsBytes(outHdrExif, "HDR-OWNER") == incSer,
                            "HDR JPEG serial/owner privacy mismatch");

                    sony2fuji_hdr_sdr_export_config_v2 sdrV2{};
                    sdrV2.base.version = SONY2FUJI_HDR_VERSION;
                    sdrV2.base.struct_size = sizeof(sdrV2);
                    sdrV2.base.output_format = SONY2FUJI_OUTPUT_JPEG;
                    sdrV2.base.quality = 92;
                    sdrV2.base.metadata_source_path = privSrcStr.c_str();
                    std::copy_n(privInfo.source_sha256, 32, sdrV2.base.source_sha256);
                    sdrV2.metadata_policy =
                        (incLoc ? SONY2FUJI_HDR_METADATA_INCLUDE_LOCATION : 0u) |
                        (incSer ? SONY2FUJI_HDR_METADATA_INCLUDE_SERIAL_NUMBERS : 0u);
                    const auto outSdr = root / ("hdr-sdr-priv-" + std::to_string(int(incLoc)) + "-" + std::to_string(int(incSer)) + ".jpg");
                    require(sony2fuji_hdr_export_sdr(&privPair, &sdrV2.base, outSdr.u8string().c_str(), &diagnostic) == SONY2FUJI_STATUS_OK,
                            "HDR SDR v2 privacy export failed");
                    const auto outSdrBytes = read(outSdr);
                    const auto outSdrExif = sony2fuji::hdr::jpegExif(outSdrBytes.data(), outSdrBytes.size());
                    require(hasGpsMarker(outSdrExif) == incLoc, "HDR SDR v2 GPS privacy mismatch");
                    require(containsBytes(outSdrExif, "HDR-BODYS") == incSer &&
                            containsBytes(outSdrExif, "HDR-LENSS") == incSer &&
                            containsBytes(outSdrExif, "HDR-OWNER") == incSer,
                            "HDR SDR v2 serial/owner privacy mismatch");
                }
            }
            sony2fuji_hdr_release_pair(&privPair);
        }
        const auto camera=(std::filesystem::path(TEST_FIXTURE_DIR)/"bayer-demosaic.dng").u8string();
        const auto cameraOutput=(root/"camera-hdr.jpg").u8string();
        pair=init<sony2fuji_hdr_image_pair_v1>();
        require(sony2fuji_hdr_decode_camera_raw(nullptr,camera.c_str(),&options,&pair,&diagnostic)==SONY2FUJI_STATUS_OK,
            "camera RAW development failed with the portable file adapter");
        require(sony2fuji_hdr_export_jpeg(&pair,&config,cameraOutput.c_str(),&diagnostic)==SONY2FUJI_STATUS_OK,
            "portable camera RAW gain-map export failed");
        sony2fuji_hdr_release_pair(&pair);
        pair=init<sony2fuji_hdr_image_pair_v1>();
        require(sony2fuji_hdr_decode(cameraOutput.c_str(),&options,&pair,&diagnostic)==SONY2FUJI_STATUS_OK &&
            pair.native_width==128 && pair.native_height==96 && pair.hdr.content_headroom>1,
            "portable camera RAW gain-map round trip lost its canvas or highlights");
        sony2fuji_hdr_release_pair(&pair);
        const auto legacy=(std::filesystem::path(TEST_FIXTURE_DIR)/"hdr/apple-legacy-macos26.jpg").u8string();
        info=init<sony2fuji_hdr_source_info_v1>();
        const auto legacyBytes=read(std::filesystem::u8path(legacy));
        require(sony2fuji::hdr::jpegColorDescription(legacyBytes.data(),legacyBytes.size())==SONY2FUJI_HDR_COLOR_UNKNOWN &&
            sony2fuji::hdr::jpegColorDescription(legacyBytes.data(),legacyBytes.size(),true)==SONY2FUJI_HDR_COLOR_SRGB,
            "EXIF sRGB fallback must be explicit and restricted to Apple legacy");
        try { sony2fuji::hdr::probeAppleJPEG(original.data(),original.size());require(false,"RGB gain map admitted as Apple monochrome"); }
        catch(const sony2fuji::hdr::Error& error) {require(error.reason==SONY2FUJI_HDR_REASON_MALFORMED_AUX,"RGB gain-map rejection changed");}
        const auto legacyXML=sony2fuji::hdr::jpegGainMapXMP(legacyBytes.data(),legacyBytes.size());
        for(const auto& change : {std::pair<std::string,std::string>{"<HDRToneMap:OffsetHDR>0.000010","<HDRToneMap:OffsetHDR>-0.00001"},
            {"<HDRToneMap:Version>1","<HDRToneMap:Version>2"},
            {"urn:com:apple:photo:2020:aux:hdrgainmap","urn:invalid:apple:photo:auxiliary"}}) {
            std::string invalidXML(legacyXML.begin(),legacyXML.end());const auto at=invalidXML.find(change.first);
            require(at!=std::string::npos,"legacy metadata fixture changed");invalidXML.replace(at,change.first.size(),change.second);
            try { sony2fuji::hdr::appleGainMapMetadata(invalidXML.data(),invalidXML.size());require(false,"invalid legacy Apple metadata admitted"); }
            catch(const sony2fuji::hdr::Error& error) {require(error.reason==SONY2FUJI_HDR_REASON_MALFORMED_AUX ||
                error.reason==SONY2FUJI_HDR_REASON_UNSUPPORTED_VERSION,"invalid legacy metadata has wrong diagnostic");}
        }
        require(sony2fuji_hdr_probe(legacy.c_str(),&info,&diagnostic)==SONY2FUJI_STATUS_OK &&
            info.protocol==SONY2FUJI_HDR_PROTOCOL_APPLE,"legacy Apple element XMP must use the Apple protocol");
        for(auto intent : {SONY2FUJI_INTENT_PREVIEW,SONY2FUJI_INTENT_FINAL}) {
            options.intent=intent;options.long_edge=intent==SONY2FUJI_INTENT_PREVIEW ? 32 : 0;
            pair=init<sony2fuji_hdr_image_pair_v1>();
            require(sony2fuji_hdr_decode(legacy.c_str(),&options,&pair,&diagnostic)==SONY2FUJI_STATUS_OK,"legacy Apple JPEG decode failed");
            const auto* pixels=static_cast<const float*>(pair.hdr.data);
            require(*std::max_element(pixels,pixels+pair.hdr.width*pair.hdr.height*3)>2,"legacy Apple gain map was lost");
            if(intent==SONY2FUJI_INTENT_FINAL) {
                for(unsigned x : {8u,24u,40u,56u})
                    require(std::abs(pixels[(16*pair.hdr.width+x)*3+1]-.5f*(1+x/16))<.06f,"legacy Apple logarithmic gain differs from authored HDR");
            }
            sony2fuji_hdr_release_pair(&pair);
        }
        const auto strippedBaseBytes=sony2fuji::hdr::jpegBase(original.data(),original.size());
        const auto strippedBase=root/"stripped-gain-map.jpg"; write(strippedBase,strippedBaseBytes);
        require(sony2fuji_hdr_probe(strippedBase.u8string().c_str(),&info,&diagnostic)==SONY2FUJI_STATUS_UNSUPPORTED &&
            diagnostic.reason==SONY2FUJI_HDR_REASON_NOT_HDR,
            "single-stream JPEG with stripped gain-map tail must downgrade to NOT_HDR");
        require(sony2fuji::inspectSdrJpegMpf(strippedBase)==0,
            "single-stream JPEG with stripped MPF tail must be accepted by SDR MPF validator");
        {
            auto plainBytes=sony2fuji::hdr::encodeSDRJPEG(synthetic.sdr,95);
            const std::string wechatXmp=std::string("http://ns.adobe.com/xap/1.0/\0",29)+
                "<x:xmpmeta xmlns:x=\"adobe:ns:meta/\"><rdf:RDF xmlns:rdf=\"http://www.w3.org/1999/02/22-rdf-syntax-ns#\">"
                "<rdf:Description xmlns:Container=\"http://ns.google.com/photos/1.0/container/\" "
                "xmlns:Item=\"http://ns.google.com/photos/1.0/container/item/\" "
                "xmlns:hdrgm=\"http://ns.adobe.com/hdr-gain-map/1.0/\" hdrgm:Version=\"1.0\">"
                "<Container:Directory><rdf:Seq>"
                "<rdf:li rdf:parseType=\"Resource\"><Container:Item Item:Semantic=\"Primary\" Item:Mime=\"image/jpeg\"/></rdf:li>"
                "<rdf:li rdf:parseType=\"Resource\"><Container:Item Item:Semantic=\"GainMap\" Item:Mime=\"image/jpeg\" Item:Length=\"954689\"/></rdf:li>"
                "</rdf:Seq></Container:Directory></rdf:Description></rdf:RDF></x:xmpmeta>";
            const uint16_t segLen=static_cast<uint16_t>(wechatXmp.size()+2);
            std::vector<uint8_t> app1{0xff,0xe1,static_cast<uint8_t>(segLen>>8),static_cast<uint8_t>(segLen&0xff)};
            app1.insert(app1.end(),wechatXmp.begin(),wechatXmp.end());
            plainBytes.insert(plainBytes.begin()+2,app1.begin(),app1.end());
            const auto wechatStripped=root/"wechat-orphan-hdrgm.jpg"; write(wechatStripped,plainBytes);
            require(sony2fuji_hdr_probe(wechatStripped.u8string().c_str(),&info,&diagnostic)==SONY2FUJI_STATUS_UNSUPPORTED &&
                diagnostic.reason==SONY2FUJI_HDR_REASON_NOT_HDR,
                "WeChat-compressed single-stream JPEG with orphan hdrgm XMP must classify as NOT_HDR");

            auto truncatedAux=plainBytes;
            const uint8_t partialSecondJpeg[]={0xff,0xd8,0xff,0xe0,0x00,0x10,'J','F','I','F',0x00};
            truncatedAux.insert(truncatedAux.end(),std::begin(partialSecondJpeg),std::end(partialSecondJpeg));
            const auto brokenAux=root/"truncated-secondary-gain-map.jpg"; write(brokenAux,truncatedAux);
            require(sony2fuji_hdr_probe(brokenAux.u8string().c_str(),&info,&diagnostic)!=SONY2FUJI_STATUS_OK &&
                diagnostic.reason!=SONY2FUJI_HDR_REASON_NOT_HDR,
                "multi-stream JPEG with truncated secondary gain-map stream must retain error diagnostic");
        }
        const auto plain=root/"plain.jpg"; write(plain,sony2fuji::hdr::encodeSDRJPEG(synthetic.sdr,95));
        require(sony2fuji_hdr_probe(plain.u8string().c_str(),&info,&diagnostic)==SONY2FUJI_STATUS_UNSUPPORTED &&
            diagnostic.reason==SONY2FUJI_HDR_REASON_NOT_HDR,"ordinary SDR must have an explicit NOT_HDR result");
        try { sony2fuji::hdr::admitMemory(UINT64_MAX); require(false,"unbounded allocation admitted"); }
        catch (const sony2fuji::hdr::Error& error) {
            const std::string msg(error.what());
            require(error.status==sony2fuji::RenderStatus::OutOfMemory &&
                error.hasMemoryBudget && error.neededBytes==UINT64_MAX &&
                error.neededBytes>error.availableBytes &&
                msg.find("needs ")!=std::string::npos &&
                msg.find("GiB")!=std::string::npos &&
                msg.find("SDR export")!=std::string::npos &&
                msg.find("smaller size")!=std::string::npos,
                "memory rejection lacks needed/available counts or suggested actions");
        }
        {
            constexpr uint64_t kMiB = 1024ull * 1024ull;
            constexpr uint64_t kGiB = 1024ull * kMiB;
            char neededBuf[64]{};
            char availableBuf[64]{};
            require(sony2fuji_hdr_format_memory_pair(
                        768ull * kMiB, 512ull * kMiB,
                        neededBuf, sizeof(neededBuf), availableBuf, sizeof(availableBuf)) == SONY2FUJI_STATUS_OK &&
                    std::string(neededBuf) == "768 MiB" && std::string(availableBuf) == "512 MiB",
                "portable memory formatter reports MiB values accurately");
            require(sony2fuji_hdr_format_memory_pair(
                        4ull * kGiB + 1ull, 4ull * kGiB,
                        neededBuf, sizeof(neededBuf), availableBuf, sizeof(availableBuf)) == SONY2FUJI_STATUS_OK &&
                    std::string(neededBuf) == "4097 MiB" && std::string(availableBuf) == "4096 MiB",
                "portable memory formatter separates close GiB values");
            uint64_t lastNeeded = 1, lastAvailable = 2;
            require(sony2fuji_hdr_get_last_memory_shortfall(&lastNeeded, &lastAvailable) == 0 &&
                    lastNeeded == 0 && lastAvailable == 0,
                "portable memory shortfall getter returns 0 when no shortfall was recorded");

            sony2fuji_session* boundarySession = nullptr;
            require(sony2fuji_session_create(&boundarySession) == SONY2FUJI_STATUS_OK,
                "portable boundary shortfall test session creation failed");
            struct BoundarySessionGuard {
                sony2fuji_session* s;
                ~BoundarySessionGuard() { if (s) sony2fuji_session_destroy(s); }
            } boundaryGuard{boundarySession};
            sony2fuji_gpu_config cpuCfg{SONY2FUJI_GPU_CONFIG_VERSION, sizeof(cpuCfg), SONY2FUJI_GPU_OFF};
            require(sony2fuji_session_set_gpu_config(boundarySession, &cpuCfg) == SONY2FUJI_STATUS_OK,
                "portable boundary shortfall test GPU config failed");
            const auto boundaryScratch = root / "boundary-shortfall-scratch";
            std::filesystem::create_directories(boundaryScratch);
            const auto boundaryMeta = root / "boundary-shortfall-meta.jpg";
            write(boundaryMeta, original);
            const auto boundaryOut = root / "boundary-shortfall-out.jpg";
            const std::string metaPath = boundaryMeta.u8string();
            const std::string scratchPath = boundaryScratch.u8string();
            const std::string outPath = boundaryOut.u8string();
            auto metaInfo = init<sony2fuji_hdr_source_info_v1>();
            auto boundaryDiag = init<sony2fuji_hdr_diagnostic_v1>();
            require(sony2fuji_hdr_probe(metaPath.c_str(), &metaInfo, &boundaryDiag) == SONY2FUJI_STATUS_OK,
                "portable boundary shortfall fixture probe failed");
            auto stream = init<sony2fuji_hdr_stream_source_v1>();
            stream.native_width = metaInfo.width;
            stream.native_height = metaInfo.height;
            stream.orientation_applied = 1;
            stream.source_intent = SONY2FUJI_INTENT_FINAL;
            stream.decode_revision = 1;
            stream.decoder_identifier = "portable-boundary-shortfall";
            std::copy_n(metaInfo.source_sha256, 32, stream.source_sha256);
            stream.finish_decode = [](void*) -> sony2fuji_status { return SONY2FUJI_STATUS_OK; };
            auto req = init<sony2fuji_hdr_request_v1>();
            req.hdr_processing_version = 1;
            req.intent = SONY2FUJI_INTENT_FINAL;
            req.temperature = 6500;
            req.crop_width = 1;
            req.crop_height = 1;
            auto expCfg = init<sony2fuji_hdr_export_config_v1>();
            expCfg.jpeg_quality = 90;
            expCfg.base_color = SONY2FUJI_HDR_COLOR_SRGB;
            expCfg.metadata_policy = SONY2FUJI_HDR_METADATA_ISO_XMP;
            expCfg.metadata_source_path = metaPath.c_str();
            std::copy_n(metaInfo.source_sha256, 32, expCfg.source_sha256);
            auto streamRes = init<sony2fuji_hdr_stream_result_v1>();

            stream.read_rows = [](void*, uint32_t, uint32_t, uint32_t, float*) -> sony2fuji_status {
                sony2fuji::hdr::admitMemory(UINT64_MAX);
                return SONY2FUJI_STATUS_OK;
            };
            require(sony2fuji_hdr_export_stream(boundarySession, &stream, &req, &expCfg, 1,
                        scratchPath.c_str(), outPath.c_str(), &streamRes, &boundaryDiag) == SONY2FUJI_STATUS_OUT_OF_MEMORY &&
                    boundaryDiag.reason == SONY2FUJI_HDR_REASON_OUT_OF_MEMORY,
                "portable FFI boundary must map admitMemory shortfall to OUT_OF_MEMORY");
            lastNeeded = 0; lastAvailable = 0;
            require(sony2fuji_hdr_get_last_memory_shortfall(&lastNeeded, &lastAvailable) == 1 &&
                    lastNeeded == UINT64_MAX && lastNeeded > lastAvailable,
                "portable FFI boundary must record needed/available shortfall bytes");

            stream.read_rows = [](void*, uint32_t, uint32_t, uint32_t, float*) -> sony2fuji_status {
                return SONY2FUJI_STATUS_OUT_OF_MEMORY;
            };
            streamRes = init<sony2fuji_hdr_stream_result_v1>();
            boundaryDiag = init<sony2fuji_hdr_diagnostic_v1>();
            require(sony2fuji_hdr_export_stream(boundarySession, &stream, &req, &expCfg, 1,
                        scratchPath.c_str(), outPath.c_str(), &streamRes, &boundaryDiag) == SONY2FUJI_STATUS_OUT_OF_MEMORY &&
                    boundaryDiag.reason == SONY2FUJI_HDR_REASON_OUT_OF_MEMORY,
                "portable non-budget stream OOM must report OUT_OF_MEMORY");
            lastNeeded = 1; lastAvailable = 2;
            require(sony2fuji_hdr_get_last_memory_shortfall(&lastNeeded, &lastAvailable) == 0 &&
                    lastNeeded == 0 && lastAvailable == 0,
                "portable FFI boundary must reset shortfall on non-budget OOM calls");

            stream.read_rows = [](void*, uint32_t, uint32_t, uint32_t, float*) -> sony2fuji_status {
                sony2fuji::hdr::admitMemory(UINT64_MAX);
                return SONY2FUJI_STATUS_OK;
            };
            streamRes = init<sony2fuji_hdr_stream_result_v1>();
            boundaryDiag = init<sony2fuji_hdr_diagnostic_v1>();
            require(sony2fuji_hdr_export_stream(boundarySession, &stream, &req, &expCfg, 1,
                        scratchPath.c_str(), outPath.c_str(), &streamRes, &boundaryDiag) == SONY2FUJI_STATUS_OUT_OF_MEMORY &&
                    sony2fuji_hdr_get_last_memory_shortfall(&lastNeeded, &lastAvailable) == 1,
                "portable FFI boundary must re-record shortfall before reset check");
            uint32_t geomW = 0, geomH = 0;
            boundaryDiag = init<sony2fuji_hdr_diagnostic_v1>();
            require(sony2fuji_hdr_geometry_size(64, 48, &req, &geomW, &geomH, &boundaryDiag) == SONY2FUJI_STATUS_OK &&
                    geomW == 64 && geomH == 48,
                "portable non-OOM geometry call after shortfall failed");
            lastNeeded = 1; lastAvailable = 2;
            require(sony2fuji_hdr_get_last_memory_shortfall(&lastNeeded, &lastAvailable) == 0 &&
                    lastNeeded == 0 && lastAvailable == 0,
                "portable FFI boundary must reset shortfall on subsequent non-OOM call");

            struct HintReset { ~HintReset() { sony2fuji::clearAndroidMemoryHint(); } } hintReset;
            sony2fuji::AndroidMemoryHint tightHint;
            tightHint.valid = true;
            tightHint.availMemBytes = 220ull << 20;
            tightHint.thresholdBytes = 200ull << 20;
            tightHint.totalMemBytes = 4ull << 30;
            tightHint.lowMemory = false;
            tightHint.trimLevel = 0;
            sony2fuji::setAndroidMemoryHint(tightHint);
            bool tightRejected = false;
            try {
                sony2fuji::hdr::admitMemory(16ull << 20);
            } catch (const sony2fuji::hdr::Error& err) {
                tightRejected = (err.status == sony2fuji::RenderStatus::OutOfMemory && err.hasMemoryBudget &&
                    err.availableBytes <= (14ull << 20));
            }
            require(tightRejected, "portable admitMemory must reject allocation exceeding tight Android hint budget");
            tightHint.lowMemory = true;
            sony2fuji::setAndroidMemoryHint(tightHint);
            bool lowRejected = false;
            try {
                sony2fuji::hdr::admitMemory(1ull << 20);
            } catch (const sony2fuji::hdr::Error& err) {
                lowRejected = (err.status == sony2fuji::RenderStatus::OutOfMemory && err.availableBytes == 0);
            }
            require(lowRejected, "portable admitMemory must reject with 0 available when Android lowMemory=true");
            sony2fuji::clearAndroidMemoryHint();

            sony2fuji::setAndroidMemoryTrimLevel(80);
            bool pendingTrimRejected = false;
            try {
                sony2fuji::hdr::admitMemory(1ull << 20);
            } catch (const sony2fuji::hdr::Error& err) {
                pendingTrimRejected = (err.status == sony2fuji::RenderStatus::OutOfMemory && err.availableBytes == 0);
            }
            require(pendingTrimRejected, "portable admitMemory must honor pending TRIM_MEMORY_COMPLETE before any full hint");
            sony2fuji::clearAndroidMemoryHint();
            sony2fuji::hdr::admitMemory(1ull << 20);
        }
        if (argc==2) {
            options.intent=SONY2FUJI_INTENT_PREVIEW; options.long_edge=512;
            pair=init<sony2fuji_hdr_image_pair_v1>();
            require(sony2fuji_hdr_decode(argv[1],&options,&pair,&diagnostic)==SONY2FUJI_STATUS_OK,"real portable fixture failed");
            require(std::max(pair.hdr.width,pair.hdr.height)<=512 && pair.source_headroom>1,"real fixture lost HDR/bound");
            const auto* hdr=static_cast<const float*>(pair.hdr.data);
            const auto* sdr=static_cast<const float*>(pair.sdr.data);
            float maximum=0; double delta=0;
            for (size_t i=0;i<size_t(pair.hdr.width)*pair.hdr.height*3;++i) {
                require(std::isfinite(hdr[i]) && std::isfinite(sdr[i]),"real fixture has nonfinite pixels");
                maximum=std::max(maximum,hdr[i]); delta+=std::abs(hdr[i]-sdr[i]);
            }
            require(maximum>1.05f && delta>1,"gain-map expansion did not change real pixels");
            sony2fuji_hdr_release_pair(&pair);
#ifdef RAWLAB_HDR_TEST_APPLE_AUTHOR
            if(std::filesystem::path(argv[1]).extension()==".HEIC") {
                const auto apple=root/"apple.jpg";write(apple,authorAppleJPEG(argv[1]));
                const auto status=sony2fuji_hdr_probe(apple.u8string().c_str(),&info,&diagnostic);
                if(status)std::cerr<<"Apple JPEG status="<<status<<" reason="<<diagnostic.reason<<'\n';
                require(status==SONY2FUJI_STATUS_OK && info.protocol==SONY2FUJI_HDR_PROTOCOL_APPLE,"Apple JPEG protocol/headroom failed");
                pair=init<sony2fuji_hdr_image_pair_v1>();
                require(sony2fuji_hdr_decode(apple.u8string().c_str(),&options,&pair,&diagnostic)==SONY2FUJI_STATUS_OK,"Apple JPEG expansion failed");
                sony2fuji_hdr_release_pair(&pair);
            }
            {
                const auto iso=root/"iso.heic"; write(iso,authorISOHEIF());
                const auto isoStatus=sony2fuji_hdr_probe(iso.u8string().c_str(),&info,&diagnostic);
                if (isoStatus) std::cerr<<"ISO status="<<isoStatus<<" reason="<<diagnostic.reason<<" protocol="<<info.protocol<<'\n';
                require(isoStatus==SONY2FUJI_STATUS_OK &&
                    info.protocol==SONY2FUJI_HDR_PROTOCOL_ISO && info.content_headroom>1,"ISO HEIF association/metadata failed");
                pair=init<sony2fuji_hdr_image_pair_v1>();
                require(sony2fuji_hdr_decode(iso.u8string().c_str(),&options,&pair,&diagnostic)==SONY2FUJI_STATUS_OK &&
                    pair.hdr.width && pair.hdr.height,"ISO HEIF gain-map reconstruction failed");
                sony2fuji_hdr_release_pair(&pair);
            }
#endif
        }
        portableRasterStreamChecks(root, argc == 2 ? argv[1] : nullptr);
        std::filesystem::remove_all(root);
        std::cout<<"portable HDR file checks passed\n"; return 0;
    } catch (const std::exception& error) {
        std::cerr<<error.what()<<'\n'; std::filesystem::remove_all(root); return 1;
    }
}
