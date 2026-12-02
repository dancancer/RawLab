#include "photo_atmosphere.h"
#include "photo_geometry.h"
#include "parallel_pixels.h"
#include "simd_float.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <numeric>

namespace sony2fuji {
namespace {
constexpr int analysisLongEdge = 1024;
float smooth(float x) { x=std::clamp(x,0.f,1.f); return x*x*(3-2*x); }
float decode(float x) { return x<=.04045f ? x/12.92f : std::pow((x+.055f)/1.055f,2.4f); }
float encode(float x) { return x<=.0031308f ? 12.92f*x : 1.055f*std::pow(x,1/2.4f)-.055f; }
float luminance(const RGB& p) { return p.g+.2126f*(p.r-p.g)+.0722f*(p.b-p.g); }
bool inGamut(const RGB& p) {
    return p.r>=0 && p.r<=1 && p.g>=0 && p.g<=1 && p.b>=0 && p.b<=1;
}
bool finite(const RGB& p) { return std::isfinite(p.r) && std::isfinite(p.g) && std::isfinite(p.b); }
RGB linear(const RGB& p) { return RGB(decode(p.r),decode(p.g),decode(p.b)); }
RGB encodedExtended(const RGB& p) { return RGB(encode(p.r),encode(p.g),encode(p.b)); }
RGB encoded(const RGB& p) {
    return RGB(encode(std::clamp(p.r,0.f,1.f)),encode(std::clamp(p.g,0.f,1.f)),encode(std::clamp(p.b,0.f,1.f)));
}

// 面积平均先解 sRGB，避免高频纹理混叠进中尺度信号；完整源图只读一次。
ImageData analysisImage(const ImageData& source, int sourceWidth, int sourceHeight) {
    const double scale=std::min(1.,double(analysisLongEdge)/std::max(sourceWidth,sourceHeight));
    const int width=std::max(1,int(std::lround(sourceWidth*scale)));
    const int height=std::max(1,int(std::lround(sourceHeight*scale)));
    ImageData result(width,height);
    const double sx=double(source.width)/width, sy=double(source.height)/height;
    const double invArea=1.0/(sx*sy);
    const RGB* srcPixels=source.pixels.data();
    RGB* dstPixels=result.pixels.data();
    const int srcW=source.width, srcH=source.height;
    parallelPixelRanges(result.pixels.size(), [&](size_t first, size_t last) {
        for(size_t index=first;index<last;++index) {
            const int y=static_cast<int>(index / width), x=static_cast<int>(index % width);
            const double left=x*sx,right=(x+1)*sx,top=y*sy,bottom=(y+1)*sy;
            const int iy0=int(top), iy1=std::min(srcH,int(std::ceil(bottom)));
            const int ix0=int(left), ix1=std::min(srcW,int(std::ceil(right)));
            double r=0,g=0,b=0;
            for(int iy=iy0;iy<iy1;++iy) {
                const double wy=std::min(bottom,double(iy+1))-std::max(top,double(iy));
                const RGB* row=srcPixels+size_t(iy)*srcW;
                if(ix1-ix0>=3) {
                    const double wxLeft=std::min(right,double(ix0+1))-std::max(left,double(ix0));
                    const double wLeft=wxLeft*wy;
                    const RGB& pLeft=row[ix0];
                    r+=wLeft*decode(std::clamp(pLeft.r,0.f,1.f));
                    g+=wLeft*decode(std::clamp(pLeft.g,0.f,1.f));
                    b+=wLeft*decode(std::clamp(pLeft.b,0.f,1.f));
                    double mr=0,mg=0,mb=0;
                    for(int ix=ix0+1;ix<ix1-1;++ix) {
                        const RGB& p=row[ix];
                        mr+=decode(std::clamp(p.r,0.f,1.f));
                        mg+=decode(std::clamp(p.g,0.f,1.f));
                        mb+=decode(std::clamp(p.b,0.f,1.f));
                    }
                    r+=wy*mr; g+=wy*mg; b+=wy*mb;
                    const double wxRight=std::min(right,double(ix1))-std::max(left,double(ix1-1));
                    const double wRight=wxRight*wy;
                    const RGB& pRight=row[ix1-1];
                    r+=wRight*decode(std::clamp(pRight.r,0.f,1.f));
                    g+=wRight*decode(std::clamp(pRight.g,0.f,1.f));
                    b+=wRight*decode(std::clamp(pRight.b,0.f,1.f));
                } else {
                    for(int ix=ix0;ix<ix1;++ix) {
                        const double weight=(std::min(right,double(ix+1))-std::max(left,double(ix)))*wy;
                        const RGB& p=row[ix];
                        // 扩展工作值仅在统计里限幅；应用阶段保留其连续的工作范围。
                        r+=weight*decode(std::clamp(p.r,0.f,1.f));
                        g+=weight*decode(std::clamp(p.g,0.f,1.f));
                        b+=weight*decode(std::clamp(p.b,0.f,1.f));
                    }
                }
            }
            dstPixels[index]=RGB(r*invArea,g*invArea,b*invArea);
        }
    });
    return result;
}
std::vector<float> lumaPlane(const ImageData& image) {
    std::vector<float> result(image.pixels.size());
    for(size_t i=0;i<result.size();++i) result[i]=luminance(image.pixels[i]);
    return result;
}
// 截断窗口按实际样本数归一化，double 累加避免大面积平场的浮点漂移。
std::vector<float> mean(const std::vector<float>& in,int width,int height,int radius) {
    std::vector<float> horizontal(in.size()),out(in.size());
    for(int y=0;y<height;++y) {
        double sum=0; int right=-1,left=0;
        for(int x=0;x<width;++x) {
            const int end=std::min(width-1,x+radius),start=std::max(0,x-radius);
            while(right<end) sum+=in[size_t(y)*width+(++right)];
            while(left<start) sum-=in[size_t(y)*width+left++];
            horizontal[size_t(y)*width+x]=sum/(end-start+1);
        }
    }
    for(int x=0;x<width;++x) {
        double sum=0; int bottom=-1,top=0;
        for(int y=0;y<height;++y) {
            const int end=std::min(height-1,y+radius),start=std::max(0,y-radius);
            while(bottom<end) sum+=horizontal[size_t(++bottom)*width+x];
            while(top<start) sum-=horizontal[size_t(top++)*width+x];
            out[size_t(y)*width+x]=sum/(end-start+1);
        }
    }
    return out;
}
std::vector<float> minimum(const std::vector<float>& in,int width,int height,int radius) {
    std::vector<float> horizontal(in.size()),out(in.size());
    auto line=[&](int count,int stride,int offset,const std::vector<float>& source,std::vector<float>& target) {
        std::deque<int> queue; int right=-1;
        for(int i=0;i<count;++i) {
            while(right<std::min(count-1,i+radius)) {
                ++right;
                while(!queue.empty() && source[offset+queue.back()*stride]>=source[offset+right*stride]) queue.pop_back();
                queue.push_back(right);
            }
            while(queue.front()<i-radius) queue.pop_front();
            target[offset+i*stride]=source[offset+queue.front()*stride];
        }
    };
    for(int y=0;y<height;++y) line(width,1,y*width,in,horizontal);
    for(int x=0;x<width;++x) line(height,width,x,horizontal,out);
    return out;
}
struct GuidedField { std::vector<float> slope,intercept,variance; };
GuidedField guided(const std::vector<float>& guide,const std::vector<float>& input,
                   int width,int height,int radius,float epsilon) {
    const auto mI=mean(guide,width,height,radius),mP=mean(input,width,height,radius);
    std::vector<float> ii(guide.size()),ip(guide.size());
    for(size_t i=0;i<guide.size();++i) { ii[i]=guide[i]*guide[i]; ip[i]=guide[i]*input[i]; }
    const auto mII=mean(ii,width,height,radius),mIP=mean(ip,width,height,radius);
    GuidedField result; result.variance.resize(guide.size());
    for(size_t i=0;i<guide.size();++i) {
        const float variance=std::max(0.f,mII[i]-mI[i]*mI[i]);
        result.variance[i]=variance;
        ii[i]=(mIP[i]-mI[i]*mP[i])/(variance+epsilon);
        ip[i]=mP[i]-ii[i]*mI[i];
    }
    result.slope=mean(ii,width,height,radius); result.intercept=mean(ip,width,height,radius);
    return result;
}
float sample(const std::vector<float>& field,int width,int height,float x,float y) {
    x=std::clamp(x,0.f,float(width-1)); y=std::clamp(y,0.f,float(height-1));
    const int x0=int(x),y0=int(y),x1=std::min(x0+1,width-1),y1=std::min(y0+1,height-1);
    const float dx=x-x0,dy=y-y0;
    return (1-dy)*((1-dx)*field[size_t(y0)*width+x0]+dx*field[size_t(y0)*width+x1])+
        dy*((1-dx)*field[size_t(y1)*width+x0]+dx*field[size_t(y1)*width+x1]);
}
uint64_t fingerprint(const ImageData& image) {
    uint64_t hash=14695981039346656037ull;
    for(const auto& p:image.pixels) for(float v:{p.r,p.g,p.b}) {
        uint32_t bits; std::memcpy(&bits,&v,sizeof(bits));
        for(int byte=0;byte<4;++byte) { hash^=(bits>>(byte*8))&255; hash*=1099511628211ull; }
    }
    return hash;
}
void analyzeDehaze(const ImageData& image,DehazeAnalysis& result,ProcessingVersion version) {
    const int width=image.width,height=image.height;
    const int radius=std::max(1,int(std::lround(std::max(width,height)*.0075)));
    std::vector<float> dark(image.pixels.size());
    for(size_t i=0;i<dark.size();++i) {
        const auto& p=image.pixels[i]; dark[i]=std::min({p.r,p.g,p.b});
    }
    dark=minimum(dark,width,height,radius);
    std::vector<size_t> order(dark.size()); std::iota(order.begin(),order.end(),0);
    const size_t count=std::max(size_t(1),dark.size()/500);
    // 相等时固定索引顺序，避免不同标准库在大平场选择不同空气光。
    auto better=[&](size_t a,size_t b) { return dark[a]!=dark[b] ? dark[a]>dark[b] : a<b; };
    std::partial_sort(order.begin(),order.begin()+count,order.end(),better);
    double r=0,g=0,b=0;
    for(size_t i=0;i<count;++i) {
        const auto& p=image.pixels[order[i]]; r+=p.r;g+=p.g;b+=p.b;
    }
    const RGB air(r/count,g/count,b/count);
    const float gray=luminance(air);
    // 中性占主导，限制偶然亮色物体引入的整体色偏。
    result.airlight=RGB(std::clamp(.85f*gray+.15f*air.r,.1f,.95f),
        std::clamp(.85f*gray+.15f*air.g,.1f,.95f),std::clamp(.85f*gray+.15f*air.b,.1f,.95f));
    for(size_t i=0;i<dark.size();++i) {
        const auto& p=image.pixels[i];
        dark[i]=std::min({p.r/result.airlight.r,p.g/result.airlight.g,p.b/result.airlight.b});
    }
    dark=minimum(dark,width,height,radius);
    const float minimumTransmission = version == ProcessingVersion::BasicV3 ? .2f : .5f;
    for(auto& v:dark) v=std::clamp(1-.85f*v,minimumTransmission,1.f);
    const auto field=guided(lumaPlane(image),dark,width,height,2*radius,.001f);
    result.width=width; result.height=height; result.slope=field.slope; result.intercept=field.intercept;
    result.variance=field.variance;
    ++result.builds;
}
RGB boundedMove(const RGB& p,const RGB& delta) {
    float scale=1;
    const float values[]={p.r,p.g,p.b},deltas[]={delta.r,delta.g,delta.b};
    for(int c=0;c<3;++c) {
        if(deltas[c]>0) scale=std::min(scale,(1-values[c])/deltas[c]);
        if(deltas[c]<0) scale=std::min(scale,-values[c]/deltas[c]);
    }
    return RGB(p.r+scale*delta.r,p.g+scale*delta.g,p.b+scale*delta.b);
}
RGB softBoundedMove(const RGB& p,const RGB& delta) {
    float pressure=0;
    const float values[]={p.r,p.g,p.b},deltas[]={delta.r,delta.g,delta.b};
    for(int c=0;c<3;++c) {
        if(deltas[c]>0) pressure=std::max(pressure,deltas[c]/(1-values[c]));
        if(deltas[c]<0) pressure=std::max(pressure,-deltas[c]/values[c]);
    }
    // 在到达边界前连续压缩，避免有色高光被投到同一面而出现斑块。
    const float scale=1/(1+pressure);
    return RGB(p.r+scale*delta.r,p.g+scale*delta.g,p.b+scale*delta.b);
}
} // namespace

bool AtmosphereOptions::valid() const {
    return std::isfinite(clarity) && std::abs(clarity)<=1 &&
           std::isfinite(dehaze) && std::abs(dehaze)<=1 &&
           std::isfinite(texture) && std::abs(texture)<=1;
}
ClarityField buildClarityField(const ImageData& image, int sourceWidth, int sourceHeight, ProcessingVersion version) {
    ClarityField field;
    if (image.width <= 0 || image.height <= 0) return field;
    if (sourceWidth <= 0 || sourceHeight <= 0) { sourceWidth = image.width; sourceHeight = image.height; }
    const auto analysis = analysisImage(image, sourceWidth, sourceHeight);
    const int width = analysis.width, height = analysis.height;
    const int radius = std::max(1, int(std::lround(std::max(width, height) * .01)));
    const bool basicV3 = version == ProcessingVersion::BasicV3;
    auto guide = lumaPlane(analysis);
    if (basicV3) for (auto& value : guide) value = std::sqrt(std::max(value, 0.f));
    auto medium = basicV3 ? guide : mean(guide, width, height, std::max(1, radius / 8));
    const auto base = guided(medium, medium, width, height, radius, basicV3 ? .02f : .001f);
    std::vector<float> residual(guide.size());
    for (size_t i = 0; i < guide.size(); ++i) {
        const float difference = medium[i] - (base.slope[i] * medium[i] + base.intercept[i]);
        const float edge = 1 / (1 + base.variance[i] / .002f);
        residual[i] = basicV3 ? std::clamp(difference, -.15f, .15f) :
            std::clamp(difference, -.08f, .08f) * edge * edge * smooth(std::abs(difference) / .001f);
    }
    field.version = version;
    field.width = width;
    field.height = height;
    field.medium = std::move(medium);
    field.residual = std::move(residual);
    return field;
}

void applyClarityWithField(ImageData& image, float amount, const ClarityField& field, const SubRectMap& roiMap) {
    if (amount == 0 || image.width <= 0 || image.height <= 0 || field.empty()) return;
    const bool basicV3 = field.version == ProcessingVersion::BasicV3;
    const bool hasRoi = roiMap.active();
    const int width = field.width, height = field.height;
    parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
        for (size_t index = first; index < last; ++index) {
            const int y = static_cast<int>(index / image.width), x = static_cast<int>(index % image.width);
            auto& encodedPixel = image.pixels[index]; if (!finite(encodedPixel)) continue;
            const bool bounded = inGamut(encodedPixel);
            const auto p = linear(encodedPixel); const float luma = luminance(p);
            const float ax = hasRoi
                ? float(roiMap.sourceX0 + (double(x) + 0.5) * roiMap.sourceSpanX / image.width) * width / roiMap.fullWidth - .5f
                : (x + .5f) * width / image.width - .5f;
            const float ay = hasRoi
                ? float(roiMap.sourceY0 + (double(y) + 0.5) * roiMap.sourceSpanY / image.height) * height / roiMap.fullHeight - .5f
                : (y + .5f) * height / image.height - .5f;
            if (basicV3) {
                if (luma <= 0) continue;
                const float root = std::sqrt(luma);
                const float weight = smooth(root / .1f) * (1 - .6f * smooth((root - .85f) / .15f));
                const float strength = amount > 0 ? 1.36f * amount : -.8f * std::pow(-amount, .75f);
                const float adjusted = std::max(0.f, root + strength * weight * sample(field.residual, width, height, ax, ay));
                const float gain = adjusted * adjusted / luma - 1;
                if (bounded) encodedPixel = encoded(boundedMove(p, RGB(p.r * gain, p.g * gain, p.b * gain)));
                else if (gain < 0) encodedPixel = encodedExtended(RGB(p.r * (1 + gain), p.g * (1 + gain), p.b * (1 + gain)));
                continue;
            }
            const float coarse = sample(field.medium, width, height, ax, ay);
            const float fineGuard = 1 - smooth(std::abs(luma - coarse) / .08f);
            const float lightGuard = smooth((luma - .01f) / .12f) * (1 - smooth((luma - .65f) / .3f));
            const float delta = 1.5f * amount * sample(field.residual, width, height, ax, ay) * fineGuard * lightGuard;
            if (std::abs(delta) < 1e-8f || luma <= 0) continue;
            const float gain = std::max(-1.f, delta / luma);
            if (bounded) encodedPixel = encoded(boundedMove(p, RGB(p.r * gain, p.g * gain, p.b * gain)));
            // 收缩扩展工作值仍连续；向外扩张在色域边界停止，不能先截断旧 tone/LUT。
            else if (gain < 0) encodedPixel = encodedExtended(RGB(p.r * (1 + gain), p.g * (1 + gain), p.b * (1 + gain)));
        }
    });
}

void applyClarity(ImageData& image, float amount, int sourceWidth, int sourceHeight, ProcessingVersion version) {
    if (amount == 0 || image.width <= 0 || image.height <= 0) return;
    const auto field = buildClarityField(image, sourceWidth, sourceHeight, version);
    applyClarityWithField(image, amount, field, {});
}

DehazeAnalysis buildDehazeAnalysis(const ImageData& image, int sourceWidth, int sourceHeight, ProcessingVersion version) {
    DehazeAnalysis state;
    if (image.width <= 0 || image.height <= 0) return state;
    if (sourceWidth <= 0 || sourceHeight <= 0) { sourceWidth = image.width; sourceHeight = image.height; }
    const auto analysis = analysisImage(image, sourceWidth, sourceHeight);
    analyzeDehaze(analysis, state, version);
    state.fingerprint = fingerprint(analysis);
    state.processingVersion = version;
    state.sourceWidth = sourceWidth;
    state.sourceHeight = sourceHeight;
    state.workingWidth = image.width;
    state.workingHeight = image.height;
    return state;
}

const DehazeAnalysis& resolveDehazeAnalysis(const ImageData& image, DehazeAnalysis* cache,
    int sourceWidth, int sourceHeight, ProcessingVersion version, DehazeAnalysis& local) {
    if (image.width <= 0 || image.height <= 0) return local;
    if (sourceWidth <= 0 || sourceHeight <= 0) { sourceWidth = image.width; sourceHeight = image.height; }
    const auto analysis = analysisImage(image, sourceWidth, sourceHeight);
    auto& state = cache ? *cache : local;
    const auto key = fingerprint(analysis);
    if (state.slope.empty() || state.processingVersion != version || state.fingerprint != key ||
        state.sourceWidth != sourceWidth || state.sourceHeight != sourceHeight ||
        state.workingWidth != image.width || state.workingHeight != image.height) {
        analyzeDehaze(analysis, state, version);
        state.fingerprint = key;
        state.processingVersion = version;
        state.sourceWidth = sourceWidth;
        state.sourceHeight = sourceHeight;
        state.workingWidth = image.width;
        state.workingHeight = image.height;
    }
    return state;
}

void applyDehazeWithAnalysis(ImageData& image, float amount, const DehazeAnalysis& state, const SubRectMap& roiMap) {
    if (amount == 0 || image.width <= 0 || image.height <= 0 || state.slope.empty() || state.width <= 0 || state.height <= 0) return;
    const bool basicV3 = state.processingVersion == ProcessingVersion::BasicV3;
    const bool hasRoi = roiMap.active();
    const auto a = state.airlight;
    parallelPixelRanges(image.pixels.size(), [&](size_t first, size_t last) {
        for (size_t index = first; index < last; ++index) {
            const int y = static_cast<int>(index / image.width), x = static_cast<int>(index % image.width);
            auto& encodedPixel = image.pixels[index]; if (!finite(encodedPixel)) continue;
            const bool bounded = inGamut(encodedPixel);
            if (amount > 0 && !bounded) continue;
            const auto p = linear(encodedPixel); const float luma = luminance(p);
            const float ax = hasRoi
                ? float(roiMap.sourceX0 + (double(x) + 0.5) * roiMap.sourceSpanX / image.width) * state.width / roiMap.fullWidth - .5f
                : (x + .5f) * state.width / image.width - .5f;
            const float ay = hasRoi
                ? float(roiMap.sourceY0 + (double(y) + 0.5) * roiMap.sourceSpanY / image.height) * state.height / roiMap.fullHeight - .5f
                : (y + .5f) * state.height / image.height - .5f;
            const float t = std::clamp(sample(state.slope, state.width, state.height, ax, ay) * luma +
                sample(state.intercept, state.width, state.height, ax, ay), basicV3 ? .2f : .5f, 1.f);
            RGB delta;
            if (amount > 0) {
                const float variance = sample(state.variance, state.width, state.height, ax, ay);
                const float flatBright = smooth((luma - .08f) / .22f) * (1 - smooth(variance / .001f));
                // 有理暗部权重避免 smoothstep 的陡导数在灰阶渐变里造成反转。
                const float protect = basicV3 ? (luma / (luma + .015f)) * (1 - .4f * smooth((luma - .6f) / .35f)) :
                    (luma / (luma + .03f)) * (1 - .8f * smooth((luma - .5f) / .4f)) * (1 - .75f * flatBright);
                const float effective = std::max(basicV3 ? .2f : .5f, 1 - amount * protect * (1 - t));
                const float gain = 1 / effective - 1;
                delta = RGB((p.r - a.r) * gain, (p.g - a.g) * gain, (p.b - a.b) * gain);
            } else {
                const float haze = basicV3 ? -amount * .6f * (.5f + .5f * (1 - t)) : -amount * .45f * (.25f + .75f * (1 - t));
                delta = RGB((a.r - p.r) * haze, (a.g - p.g) * haze, (a.b - p.b) * haze);
            }
            if (std::max({std::abs(delta.r), std::abs(delta.g), std::abs(delta.b)}) < 1e-8f) continue;
            encodedPixel = bounded ? encoded(amount > 0 ? softBoundedMove(p, delta) : boundedMove(p, delta)) :
                encodedExtended(RGB(p.r + delta.r, p.g + delta.g, p.b + delta.b));
        }
    });
}

void applyDehaze(ImageData& image, float amount, DehazeAnalysis* cache, int sourceWidth, int sourceHeight, ProcessingVersion version) {
    if (amount == 0 || image.width <= 0 || image.height <= 0) return;
    DehazeAnalysis local;
    const auto& state = resolveDehazeAnalysis(image, cache, sourceWidth, sourceHeight, version, local);
    applyDehazeWithAnalysis(image, amount, state, {});
}

float textureBlurSigma(int width, int height) {
    const float diag = std::hypot(float(std::max(1, width)), float(std::max(1, height)));
    return std::clamp(0.0012f * diag, 0.75f, 4.0f);
}

void applyTexture(ImageData& image, float amount, int sourceWidth, int sourceHeight) {
    if (!std::isfinite(amount) || amount == 0.0f || image.width <= 0 || image.height <= 0 || image.pixels.empty()) return;
    amount = std::clamp(amount, -1.0f, 1.0f);
    const int w = image.width;
    const int h = image.height;
    const size_t count = static_cast<size_t>(w) * static_cast<size_t>(h);
    if (image.pixels.size() != count) return;

    const int diagW = sourceWidth > 0 ? sourceWidth : w;
    const int diagH = sourceHeight > 0 ? sourceHeight : h;
    const float sigma = textureBlurSigma(diagW, diagH);
    const int radius = std::clamp(static_cast<int>(std::ceil(3.0f * sigma)), 2, 12);
    const int tapCount = 2 * radius + 1;

    std::vector<float> weights(static_cast<size_t>(tapCount));
    float weightSum = 0.0f;
    const float invTwoSigmaSq = 0.5f / (sigma * sigma);
    for (int k = -radius; k <= radius; ++k) {
        const float wt = std::exp(-float(k * k) * invTwoSigmaSq);
        weights[static_cast<size_t>(k + radius)] = wt;
        weightSum += wt;
    }
    for (float& wt : weights) wt /= weightSum;

    const auto& srgbLut = simd::SrgbTransferLut::instance();
    auto linearFast = [&](const RGB& p) noexcept -> RGB {
        return RGB(srgbLut.decode(p.r), srgbLut.decode(p.g), srgbLut.decode(p.b));
    };
    auto encodedFast = [&](const RGB& p) noexcept -> RGB {
        return RGB(srgbLut.encode(std::clamp(p.r, 0.0f, 1.0f)),
                   srgbLut.encode(std::clamp(p.g, 0.0f, 1.0f)),
                   srgbLut.encode(std::clamp(p.b, 0.0f, 1.0f)));
    };
    auto encodedExtendedFast = [&](const RGB& p) noexcept -> RGB {
        return RGB(srgbLut.encode(p.r), srgbLut.encode(p.g), srgbLut.encode(p.b));
    };
    auto extractRootRow = [&](const RGB* srcRow, float* dstRoot, RGB* dstLinear) noexcept {
        for (int x = 0; x < w; ++x) {
            const RGB& enc = srcRow[x];
            if (!finite(enc)) {
                dstRoot[x] = 0.0f;
                if (dstLinear) dstLinear[x] = RGB(0.0f, 0.0f, 0.0f);
                continue;
            }
            const RGB p = linearFast(enc);
            const float lum = std::max(0.0f, luminance(p));
            if (!finite(p) || !std::isfinite(lum)) {
                dstRoot[x] = 0.0f;
                if (dstLinear) dstLinear[x] = RGB(0.0f, 0.0f, 0.0f);
                continue;
            }
            if (dstLinear) dstLinear[x] = p;
            dstRoot[x] = std::sqrt(lum);
        }
    };

    const simd::RowPartitionPlan plan = simd::RowPartitionPlan::build(w, h, radius);
    const size_t rowStride = static_cast<size_t>(w);
    const int boundaryRowsPerCut = 2 * radius;

    std::vector<float> boundaryRoot;
    if (plan.numPartitions > 1) {
        const int numCuts = plan.numPartitions - 1;
        boundaryRoot.resize(static_cast<size_t>(numCuts) *
                            static_cast<size_t>(boundaryRowsPerCut) * rowStride);
        parallelRowRanges(numCuts, w * boundaryRowsPerCut, [&](int firstCut, int lastCut) {
            for (int b = firstCut; b < lastCut; ++b) {
                const int cutRow = plan.starts[static_cast<size_t>(b + 1)];
                float* cutBase = boundaryRoot.data() +
                    static_cast<size_t>(b) * static_cast<size_t>(boundaryRowsPerCut) * rowStride;
                for (int dy = -radius; dy < radius; ++dy) {
                    const int sy = cutRow + dy;
                    const RGB* srcRow = image.pixels.data() + static_cast<size_t>(sy) * rowStride;
                    extractRootRow(srcRow, cutBase + static_cast<size_t>(dy + radius) * rowStride, nullptr);
                }
            }
        });
    }

    parallelRowRanges(plan.numPartitions, plan.colsPerPartition(w, h), [&](int firstPart, int lastPart) {
        static constexpr int kMaxTextureTaps = 25;
        const int yBegin = plan.starts[static_cast<size_t>(firstPart)];
        const int yEnd = plan.starts[static_cast<size_t>(lastPart)];
        const int linearRingSize = radius + 1;

        std::vector<float> rootRing(static_cast<size_t>(tapCount) * rowStride);
        std::vector<float> horizRing(static_cast<size_t>(tapCount) * rowStride);
        std::vector<RGB> linearRing(static_cast<size_t>(linearRingSize) * rowStride);
        std::vector<int> linearRowTag(static_cast<size_t>(linearRingSize), -1);
        std::vector<float> rowBlur(rowStride);

        auto rootSlot = [&](int rowIdx) noexcept -> float* {
            return rootRing.data() + static_cast<size_t>(simd::ringSlot(rowIdx, tapCount)) * rowStride;
        };
        auto horizSlot = [&](int rowIdx) noexcept -> float* {
            return horizRing.data() + static_cast<size_t>(simd::ringSlot(rowIdx, tapCount)) * rowStride;
        };
        auto boundaryRow = [&](int boundaryIdx, int slot) noexcept -> const float* {
            return boundaryRoot.data() +
                (static_cast<size_t>(boundaryIdx) * static_cast<size_t>(boundaryRowsPerCut) +
                 static_cast<size_t>(slot)) * rowStride;
        };
        auto loadAndConvolveHoriz = [&](int rowIdx) noexcept {
            const int sy = std::clamp(rowIdx, 0, h - 1);
            float* dstRoot = rootSlot(rowIdx);
            if (firstPart > 0 && sy < yBegin + radius) {
                std::memcpy(dstRoot, boundaryRow(firstPart - 1, sy - (yBegin - radius)),
                            rowStride * sizeof(float));
            } else if (lastPart < plan.numPartitions && sy >= yEnd - radius) {
                std::memcpy(dstRoot, boundaryRow(lastPart - 1, sy - (yEnd - radius)),
                            rowStride * sizeof(float));
            } else if (rowIdx >= h) {
                std::memcpy(dstRoot, rootSlot(h - 1), rowStride * sizeof(float));
            } else {
                const RGB* srcRow = image.pixels.data() + static_cast<size_t>(sy) * rowStride;
                RGB* dstLin = nullptr;
                if (rowIdx >= yBegin && rowIdx < yEnd) {
                    const int linSlot = simd::ringSlot(rowIdx, linearRingSize);
                    dstLin = linearRing.data() + static_cast<size_t>(linSlot) * rowStride;
                    linearRowTag[static_cast<size_t>(linSlot)] = rowIdx;
                }
                extractRootRow(srcRow, dstRoot, dstLin);
            }
            simd::convolveRowHorizontal(dstRoot, horizSlot(rowIdx), w, weights.data(), radius);
        };

        for (int m = yBegin - radius; m < yBegin + radius; ++m) {
            loadAndConvolveHoriz(m);
        }

        const float* horizPtrs[kMaxTextureTaps];
        for (int y = yBegin; y < yEnd; ++y) {
            checkProcessingCancellation();
            loadAndConvolveHoriz(y + radius);
            for (int k = -radius; k <= radius; ++k) {
                horizPtrs[k + radius] = horizSlot(y + k);
            }
            simd::convolveRowVertical(horizPtrs, rowBlur.data(), w, weights.data(), tapCount);

            const float* centerRoot = rootSlot(y);
            const int linSlot = simd::ringSlot(y, linearRingSize);
            const RGB* cachedLinear = (linearRowTag[static_cast<size_t>(linSlot)] == y)
                ? (linearRing.data() + static_cast<size_t>(linSlot) * rowStride)
                : nullptr;
            RGB* dstRow = image.pixels.data() + static_cast<size_t>(y) * rowStride;
            for (int x = 0; x < w; ++x) {
                RGB& encodedPixel = dstRow[x];
                if (!finite(encodedPixel)) continue;
                const float root = centerRoot[x];
                if (root <= 0.0f) continue;

                const float detail = root - rowBlur[static_cast<size_t>(x)];
                const float weight = smooth(root / 0.08f) * (1.0f - 0.45f * smooth((root - 0.85f) / 0.15f));
                const float delta = amount > 0.0f
                    ? 0.85f * amount * weight * (detail / (1.0f + (detail * detail) / 0.015f))
                    : 0.75f * amount * weight * detail;
                if (!std::isfinite(delta) || std::abs(delta) < 1e-8f) continue;

                const RGB p = cachedLinear ? cachedLinear[x] : linearFast(encodedPixel);
                if (!finite(p)) continue;
                const float luma = std::max(0.0f, luminance(p));
                if (!std::isfinite(luma) || luma <= 0.0f) continue;

                const float adjusted = std::max(0.0f, root + delta);
                const float gain = adjusted * adjusted / luma - 1.0f;
                if (!std::isfinite(gain)) continue;
                const bool bounded = inGamut(encodedPixel);
                if (bounded) {
                    float effGain = gain;
                    if (effGain > 0.0f) {
                        const float maxC = std::max({p.r, p.g, p.b});
                        if (maxC > 0.0f) {
                            const float maxGain = (1.0f - maxC) / maxC;
                            if (effGain > maxGain) effGain = maxGain;
                        }
                    }
                    const float factor = 1.0f + effGain;
                    encodedPixel = encodedFast(RGB(p.r * factor, p.g * factor, p.b * factor));
                } else if (gain < 0.0f) {
                    const float factor = 1.0f + gain;
                    encodedPixel = encodedExtendedFast(RGB(p.r * factor, p.g * factor, p.b * factor));
                }
            }
        }
    });
}
} // namespace sony2fuji
