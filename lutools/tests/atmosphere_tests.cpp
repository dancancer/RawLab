#include "domain/effects/photo_atmosphere.h"
#include "domain/effects/photo_dehaze_v5.h"
#include "domain/effects/photo_texture_v5.h"
#include "nlohmann/json.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <numeric>
#include <random>
#include <stdexcept>
#if defined(SONY2FUJI_ENABLE_CHROMA_DENOISE) || defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
#include <opencv2/core.hpp>
#endif

using namespace sony2fuji;
static void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
static float decode(float x) { return x <= .04045f ? x/12.92f : std::pow((x+.055f)/1.055f,2.4f); }
static float encode(float x) { return x <= .0031308f ? 12.92f*x : 1.055f*std::pow(x,1/2.4f)-.055f; }
static ImageData wave(int width, int period, float base, float amplitude) {
    ImageData image(width,128);
    for (int y=0;y<image.height;++y) for(int x=0;x<width;++x) {
        const float v=encode(base+amplitude*std::sin(6.28318530718f*x/period));
        image.at(x,y)=RGB(v,v,v);
    }
    return image;
}
static double amplitude(const ImageData& image, int period) {
    double sum=0;
    for (int x=32;x<image.width-32;++x)
        sum += decode(image.at(x,64).r)*std::sin(6.28318530718*x/period);
    return sum/(image.width-64);
}
static double mse(const ImageData& a, const ImageData& b) {
    double sum=0;
    for (size_t i=0;i<a.pixels.size();++i) {
        const float d=decode(a.pixels[i].r)-decode(b.pixels[i].r); sum+=d*d;
    }
    return sum/a.pixels.size();
}
static void identityAndRange() {
    require(AtmosphereOptions{}.valid() && !AtmosphereOptions{}.active(),"default identity");
    for(float bad : {-1.01f,1.01f,std::numeric_limits<float>::infinity(),std::numeric_limits<float>::quiet_NaN()}) {
        require(!AtmosphereOptions{bad,0}.valid() && !AtmosphereOptions{0,bad}.valid(),"finite inclusive range");
    }
    ImageData original(4,1); original.pixels={RGB(-0.f,0,0),RGB(-.2f,.4f,1.2f),RGB(.1f,.4f,.9f),RGB(1,1,1)};
    auto result=original; applyDehaze(result,0); applyClarity(result,0);
    require(std::memcmp(result.pixels.data(),original.pixels.data(),4*sizeof(RGB))==0,"zero is byte identity including extended values");
    std::mt19937 rng(7049); std::uniform_real_distribution<float> random(0,1);
    ImageData grid(257,129);
    for (auto& p:grid.pixels) p=RGB(random(rng),random(rng),random(rng));
    for (float a : {-1.f,-.5f,-.00001f,.00001f,.5f,1.f}) {
        result=grid; applyDehaze(result,a); applyClarity(result,a);
        for(const auto& p:result.pixels) for(float v : {p.r,p.g,p.b})
            require(std::isfinite(v) && v>=0 && v<=1,"finite bounded SDR extremes");
    }
}
static void clarityScaleAndProtection() {
    const auto source=wave(1024,64,.3f,.035f);
    auto positive=source, negative=source;
    applyClarity(positive,1); applyClarity(negative,-1);
    require(amplitude(positive,64)>1.03*amplitude(source,64),"positive clarity increases medium-scale contrast");
    require(amplitude(negative,64)<.97*amplitude(source,64),"negative clarity softens medium-scale contrast");
    ImageData edge(1024,128), uniform(1024,128), noise(1024,128);
    std::mt19937 rng(49); std::normal_distribution<float> normal(0,.003f);
    for(int y=0;y<128;++y) for(int x=0;x<1024;++x) {
        float v=encode(x<512?.04f:.85f); edge.at(x,y)=RGB(v,v,v);
        v=encode(.3f); uniform.at(x,y)=RGB(v,v,v);
        v=encode(.03f+normal(rng)); noise.at(x,y)=RGB(v,v,v);
    }
    auto beforeEdge=edge, beforeUniform=uniform, beforeNoise=noise;
    applyClarity(edge,1); applyClarity(uniform,1); applyClarity(noise,1);
    float maxEdge=0;
    for(size_t i=0;i<edge.pixels.size();++i) {
        maxEdge=std::max(maxEdge,std::abs(edge.pixels[i].r-beforeEdge.pixels[i].r));
        require(std::abs(uniform.pixels[i].r-beforeUniform.pixels[i].r)<1e-6,"flat field unchanged");
        require(edge.pixels[i].r==edge.pixels[i].g && edge.pixels[i].g==edge.pixels[i].b,"clarity preserves neutral gray");
    }
    std::cout << "clarity medium gain=" << amplitude(positive,64)/amplitude(source,64)
              << " edge max=" << maxEdge << " noise change MSE=" << mse(noise,beforeNoise) << '\n';
    require(maxEdge<.008f,"strong edge halo below two RGB8 codes");
    require(mse(noise,beforeNoise)<1e-7,"shadow noise is not sharpened");
}
static void hazeDirectionAndCache() {
    ImageData clear(1024,256), fog(1024,256);
    for(int y=0;y<256;++y) for(int x=0;x<1024;++x) {
        const float j=y<32?.8f:((x%64)<10?.005f:.08f+.32f*(x%64)/63);
        const float t=y<32?1.f:.55f;
        const float c=encode(j), f=encode(j*t+.8f*(1-t));
        clear.at(x,y)=RGB(c,c,c); fog.at(x,y)=RGB(f,f,f);
    }
    auto recovered=fog, added=clear; DehazeAnalysis cache;
    applyDehaze(recovered,1,&cache); applyDehaze(added,-1);
    require(mse(recovered,clear)<.75*mse(fog,clear),"positive dehaze improves known synthetic haze");
    require(added.at(5,100).r>clear.at(5,100).r,"negative dehaze adds atmospheric light");
    for(const auto& p:recovered.pixels) require(p.r==p.g && p.g==p.b,"dehaze preserves gray");
    require(cache.builds==1,"first analysis built");
    auto again=fog; applyDehaze(again,.25,&cache);
    require(cache.builds==1,"strength does not invalidate source analysis");
    again=fog; again.at(2,2)=RGB(.1,.2,.3); applyDehaze(again,1,&cache);
    require(cache.builds==2,"changed source pixels invalidate analysis");
    std::cout << "synthetic haze MSE before=" << mse(fog,clear) << " after=" << mse(recovered,clear) << '\n';
}
static void smoothSkyNoise() {
    ImageData source(1024,128);
    std::mt19937 rng(972);std::normal_distribution<float> noise(0,.002f);
    for(int y=0;y<128;++y) for(int x=0;x<1024;++x) {
        if(y<20) source.at(x,y)=RGB(encode(.8f),encode(.8f),encode(.8f));
        else source.at(x,y)=RGB(encode(.25f+noise(rng)),encode(.4f+noise(rng)),encode(.6f+noise(rng)));
    }
    auto changed=source;applyDehaze(changed,1);
    auto spread=[](const ImageData& image) {
        double mean=0,square=0;int count=0;
        for(int y=64;y<120;++y) for(int x=32;x<992;++x) {
            const float v=image.at(x,y).g;mean+=v;square+=v*v;++count;
        }
        return std::sqrt(std::max(0.,square/count-mean*mean/count/count));
    };
    const double ratio=spread(changed)/spread(source);
    std::cout<<"smooth sky encoded noise ratio="<<ratio<<'\n';
    require(ratio<1.5,"smooth bright sky noise gain stays below 1.5");
}
static void extendedWorkingContinuity() {
    for(float amount : {-1.f,1.f}) for(int control=0;control<2;++control) {
        auto inside=wave(512,64,.3f,.04f),outside=inside;
        inside.at(175,64)=RGB(.999999f,.45f,.25f);outside.at(175,64)=RGB(1.000001f,.45f,.25f);
        inside.at(287,64)=RGB(.000001f,.45f,.25f);outside.at(287,64)=RGB(-.000001f,.45f,.25f);
        if(control==0) {applyClarity(inside,amount);applyClarity(outside,amount);}
        else {applyDehaze(inside,amount);applyDehaze(outside,amount);}
        for(int x:{175,287}) {
            const auto a=inside.at(x,64),b=outside.at(x,64);
            require(std::abs(a.r-b.r)+std::abs(a.g-b.g)+std::abs(a.b-b.b)<.0001,
                "active controls continuous across finite gamut boundary");
        }
    }
}
static void scaleCacheAndGradients() {
    const auto source=wave(1024,64,.3f,.035f);
    ImageData doubled(2048,256);
    for(int y=0;y<256;++y) for(int x=0;x<2048;++x) doubled.at(x,y)=source.at(x/2,y/2);
    for(float amount:{-1.f,1.f}) for(int control=0;control<2;++control) {
        auto small=source,large=doubled;
        if(control==0) {applyClarity(small,amount);applyClarity(large,amount);}
        else {applyDehaze(small,amount);applyDehaze(large,amount);}
        float difference=0;
        for(int x=32;x<992;++x)
            difference=std::max(difference,std::abs(small.at(x,64).r-(large.at(2*x,128).r+large.at(2*x+1,128).r)*.5f));
        require(difference<.002,"source-relative spatial scale remains stable at twice resolution");
    }
    doubled.at(200,128)=RGB(.2,.3,.4);doubled.at(201,128)=RGB(.7,.6,.5);
    DehazeAnalysis cache;auto previous=doubled;applyDehaze(previous,1,&cache);
    std::swap(doubled.at(200,128),doubled.at(201,128));
    auto cached=doubled,fresh=doubled;applyDehaze(cached,1,&cache);applyDehaze(fresh,1);
    require(std::memcmp(cached.pixels.data(),fresh.pixels.data(),cached.pixels.size()*sizeof(RGB))==0,
        "same analysis averages with changed full-resolution detail match fresh analysis");
    for(float amount:{-1.f,-.01f,.01f,1.f}) for(int control=0;control<2;++control) {
        ImageData ramp(2048,64);
        for(int y=0;y<64;++y) for(int x=0;x<2048;++x) {
            const float v=encode(x/2047.f);ramp.at(x,y)=RGB(v,v,v);
        }
        if(control==0) applyClarity(ramp,amount);else applyDehaze(ramp,amount);
        for(int x=1;x<2048;++x) {
            if(ramp.at(x,32).r<ramp.at(x-1,32).r-1e-6)
                std::cerr<<"ramp control="<<control<<" amount="<<amount<<" x="<<x<<" values="<<ramp.at(x-1,32).r<<','<<ramp.at(x,32).r<<'\n';
            require(ramp.at(x,32).r>=ramp.at(x-1,32).r-1e-6,"smooth grayscale ramp has no reversals");
        }
    }
}
static void coloredHighlightHeadroom() {
    ImageData source(1024,128);
    std::mt19937 rng(922);std::normal_distribution<float> noise(0,.002f);
    for(int y=0;y<128;++y) for(int x=0;x<1024;++x) {
        const float wave=std::sin(x*6.28318530718f/64);
        const RGB p=y<20?RGB(.8,.8,.8):RGB(.75f+.2f*wave+noise(rng),.4f+.12f*wave+noise(rng),.25f+.08f*wave+noise(rng));
        source.at(x,y)=RGB(encode(p.r),encode(p.g),encode(p.b));
    }
    auto changed=source;applyDehaze(changed,1);
    int newlyClipped=0;
    for(int y=48;y<128;++y) for(int x=0;x<1024;++x)
        if(source.at(x,y).r<.999f && changed.at(x,y).r>=.9999f) ++newlyClipped;
    std::cout<<"colored highlight newly clipped pixels="<<newlyClipped<<'\n';
    require(newlyClipped==0,"dehaze retains headroom in warm textured highlights");
}
static void referenceVectors() {
    std::ifstream stream(SONY2FUJI_ATMOSPHERE_REFERENCE);
    require(stream.good(),"reference fixture exists");nlohmann::json fixture;stream>>fixture;
    const float tolerance=fixture.at("float_absolute_tolerance");
    for(const auto& item:fixture.at("cases")) {
        ImageData image(1,1);const auto& p=item.at("input");image.pixels[0]=RGB(p[0],p[1],p[2]);
        applyDehaze(image,item.at("dehaze"));const auto& e=item.at("expected");const auto a=image.pixels[0];
        require(std::abs(a.r-e[0].get<float>())<tolerance && std::abs(a.g-e[1].get<float>())<tolerance &&
            std::abs(a.b-e[2].get<float>())<tolerance,"independent binary64 atmospheric reference");
    }
}
static void viewportScaleAndThreads() {
    const auto source=wave(2051,128,.3f,.035f);
    ImageData proxy(1025,64);
    for(int y=0;y<proxy.height;++y) for(int x=0;x<proxy.width;++x)
        proxy.at(x,y)=source.at(x*2,y*2);
    DehazeAnalysis cache;
    auto reduced=proxy;
    applyDehaze(reduced,.6f,&cache,source.width,source.height);
    const int gridHeight=std::max(1,int(std::lround(source.height*1024./source.width)));
    require(cache.width==1024 && cache.height==gridHeight,"viewport analysis grid uses full source dimensions");
    require(cache.workingWidth==proxy.width && cache.sourceWidth==source.width,"cache distinguishes working and source dimensions");
    auto full=source;applyDehaze(full,.6f,&cache);
    require(cache.builds==2,"full source cannot reuse reduced analysis");
    auto again=proxy;applyDehaze(again,.6f,&cache,source.width,source.height);
    require(cache.builds==3 && std::memcmp(again.pixels.data(),reduced.pixels.data(),again.pixels.size()*sizeof(RGB))==0,
        "small-full-small analysis matches fresh reduced pixels");
    DehazeAnalysis constantCache;
    uint64_t constantKey=0;
    for(const auto size:std::vector<std::pair<int,int>>{{1024,64},{512,64},{512,32}}) {
        ImageData constant(size.first,size.second);
        std::fill(constant.pixels.begin(),constant.pixels.end(),RGB(.5f,.5f,.5f));
        applyDehaze(constant,.6f,&constantCache,source.width,source.height);
        if(constantCache.builds==1) constantKey=constantCache.fingerprint;
        require(constantCache.fingerprint==constantKey,"constant grids deliberately have identical content fingerprints");
        require(constantCache.workingWidth==size.first && constantCache.workingHeight==size.second,
            "cache records both working dimensions");
    }
    require(constantCache.builds==3,"identical grid fingerprints cannot bypass working-width or height isolation");
#if defined(SONY2FUJI_ENABLE_CHROMA_DENOISE) || defined(SONY2FUJI_ENABLE_WAVELET_DENOISE)
    struct RestoreThreads { int count=cv::getNumThreads(); ~RestoreThreads() { cv::setNumThreads(count); } } restore;
    for(const auto values:std::vector<std::vector<float>>{{1,0},{-1,0},{0,1},{0,-1},{.5f,-.5f}}) {
        for(bool viewport:{false,true}) {
            ImageData serial;
            for(int threads:{1,2,4}) {
                cv::setNumThreads(threads);
                auto current=viewport ? proxy : source;
                applyDehaze(current,values[1],nullptr,source.width,source.height);
                applyClarity(current,values[0],source.width,source.height);
                if(threads==1) serial=current;
                else require(std::memcmp(current.pixels.data(),serial.pixels.data(),current.pixels.size()*sizeof(RGB))==0,
                    "full and viewport float pixels are byte-identical at 1/2/4 threads");
            }
        }
    }
#endif
}
static void dehazeV5ReferenceAndInvariants() {
    auto dec64 = [](double v) -> double {
        const double a = std::abs(v);
        const double lin = a <= 0.04045 ? (a / 12.92) : std::pow((a + 0.055) / 1.055, 2.4);
        return v < 0.0 ? -lin : lin;
    };
    auto enc64 = [](double v) -> double {
        const double a = std::abs(v);
        const double enc = a <= 0.0031308 ? (12.92 * a) : (1.055 * std::pow(a, 1.0 / 2.4) - 0.055);
        return v < 0.0 ? -enc : enc;
    };
    auto matMul64 = [](const std::array<double, 3>& c, const GamutMat3& m) -> std::array<double, 3> {
        return {
            double(m[0][0]) * c[0] + double(m[0][1]) * c[1] + double(m[0][2]) * c[2],
            double(m[1][0]) * c[0] + double(m[1][1]) * c[1] + double(m[1][2]) * c[2],
            double(m[2][0]) * c[0] + double(m[2][1]) * c[1] + double(m[2][2]) * c[2],
        };
    };
    auto boxMinMax = [](const std::vector<double>& in, int w, int h, int r, bool isMax) {
        std::vector<double> tmp(in.size()), out(in.size());
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                double m = in[size_t(y) * w + std::max(0, x - r)];
                for (int k = std::max(0, x - r) + 1; k <= std::min(w - 1, x + r); ++k)
                    m = isMax ? std::max(m, in[size_t(y) * w + k]) : std::min(m, in[size_t(y) * w + k]);
                tmp[size_t(y) * w + x] = m;
            }
        }
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                double m = tmp[size_t(std::max(0, y - r)) * w + x];
                for (int k = std::max(0, y - r) + 1; k <= std::min(h - 1, y + r); ++k)
                    m = isMax ? std::max(m, tmp[size_t(k) * w + x]) : std::min(m, tmp[size_t(k) * w + x]);
                out[size_t(y) * w + x] = m;
            }
        }
        return out;
    };
    auto boxMean64 = [](const std::vector<double>& in, int w, int h, int r) {
        std::vector<double> tmp(in.size()), out(in.size());
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const int a = std::max(0, x - r), b = std::min(w - 1, x + r);
                double s = 0.0;
                for (int k = a; k <= b; ++k) s += in[size_t(y) * w + k];
                tmp[size_t(y) * w + x] = s / double(b - a + 1);
            }
        }
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const int a = std::max(0, y - r), b = std::min(h - 1, y + r);
                double s = 0.0;
                for (int k = a; k <= b; ++k) s += tmp[size_t(k) * w + x];
                out[size_t(y) * w + x] = s / double(b - a + 1);
            }
        }
        return out;
    };

    // 1. Independent binary64 reference table on synthetic 96x64 image (sky gradient, 2px black line,
    // pure black, pure white, colored blocks) across sRGB and DisplayP3, s = +/-0.25, +/-0.5, +/-1.
    ImageData synth(96, 64);
    for (int y = 0; y < 64; ++y) {
        for (int x = 0; x < 96; ++x) {
            if (y < 24) {
                const float t = float(y) / 23.0f;
                synth.at(x, y) = RGB(0.55f + 0.30f * t, 0.72f + 0.18f * t, 0.92f - 0.05f * t);
            } else if (y >= 24 && y < 26) {
                synth.at(x, y) = RGB(0.0f, 0.0f, 0.0f);
            } else if (y < 44) {
                if (x < 24) synth.at(x, y) = RGB(0.0f, 0.0f, 0.0f);
                else if (x < 48) synth.at(x, y) = RGB(1.0f, 1.0f, 1.0f);
                else if (x < 72) synth.at(x, y) = RGB(0.82f, 0.28f, 0.18f);
                else synth.at(x, y) = RGB(0.18f, 0.65f, 0.32f);
            } else {
                const float g = float(x) / 95.0f;
                synth.at(x, y) = RGB(g * 0.85f + 0.05f, g * 0.75f + 0.10f, 0.90f - g * 0.70f);
            }
        }
    }
    for (TargetGamut gamut : {TargetGamut::sRGB, TargetGamut::DisplayP3}) {
        const auto& toPP = targetToProPhotoMatrix(gamut);
        const auto& fromPP = proPhotoToTargetMatrix(gamut);
        const int w = synth.width, h = synth.height, n = std::max(w, h);
        const size_t cnt = size_t(w) * h;
        std::vector<std::array<double, 3>> P(cnt);
        std::vector<double> minP(cnt), guide(cnt);
        for (size_t i = 0; i < cnt; ++i) {
            const RGB px = synth.pixels[i];
            const auto ppLin = matMul64({dec64(px.r), dec64(px.g), dec64(px.b)}, toPP);
            P[i] = {enc64(std::max(0.0, ppLin[0])), enc64(std::max(0.0, ppLin[1])), enc64(std::max(0.0, ppLin[2]))};
            minP[i] = std::min({P[i][0], P[i][1], P[i][2]});
            guide[i] = 0.288 * P[i][0] + 0.712 * P[i][1];
        }
        const int r1 = std::max(1, int(std::lround(0.0075 * n)));
        const int r2 = std::max(1, int(std::lround(0.03 * n)));
        const int r3 = std::max(1, int(std::lround(0.06 * n)));
        const auto dark = boxMinMax(minP, w, h, r1, false);
        const size_t topN = std::max<size_t>(1u, cnt / 200u);
        std::vector<double> dkSorted = dark;
        std::nth_element(dkSorted.begin(), dkSorted.begin() + static_cast<ptrdiff_t>(topN - 1u),
                         dkSorted.end(), std::greater<double>());
        const double thresh = dkSorted[topN - 1u];
        std::array<double, 3> sumA{0.0, 0.0, 0.0}, sumE{0.0, 0.0, 0.0};
        size_t cntA = 0, cntE = 0;
        for (size_t i = 0; i < cnt; ++i) {
            if (dark[i] > thresh + 1e-12) { for (int c = 0; c < 3; ++c) sumA[c] += P[i][c]; ++cntA; }
            else if (std::abs(dark[i] - thresh) <= 1e-12) { for (int c = 0; c < 3; ++c) sumE[c] += P[i][c]; ++cntE; }
        }
        const double needE = std::max(0.0, double(topN) - double(cntA));
        const double scaleE = cntE > 0 ? std::min(1.0, needE / double(cntE)) : 0.0;
        std::array<double, 3> A{0.0, 0.0, 0.0};
        for (int c = 0; c < 3; ++c) A[c] = std::max((sumA[c] + sumE[c] * scaleE) / double(topN), 0.05);
        std::vector<double> q(cnt);
        for (size_t i = 0; i < cnt; ++i) q[i] = std::min({P[i][0] / A[0], P[i][1] / A[1], P[i][2] / A[2]});
        q = boxMinMax(boxMinMax(q, w, h, r2, false), w, h, r2, true);
        std::vector<double> gg(cnt), gq(cnt);
        for (size_t i = 0; i < cnt; ++i) { gg[i] = guide[i] * guide[i]; gq[i] = guide[i] * q[i]; }
        const auto mI = boxMean64(guide, w, h, r3), mQ = boxMean64(q, w, h, r3);
        const auto mII = boxMean64(gg, w, h, r3), mIQ = boxMean64(gq, w, h, r3);
        std::vector<double> aCo(cnt), bCo(cnt);
        for (size_t i = 0; i < cnt; ++i) {
            const double var = std::max(0.0, mII[i] - mI[i] * mI[i]);
            aCo[i] = (mIQ[i] - mI[i] * mQ[i]) / (var + 1e-3);
            bCo[i] = mQ[i] - aCo[i] * mI[i];
        }
        const auto slRef = boxMean64(aCo, w, h, r3), icRef = boxMean64(bCo, w, h, r3);
        double maxErr = 0.0;
        for (float s : {-1.0f, -0.5f, -0.25f, 0.25f, 0.5f, 1.0f}) {
            ImageData got = synth;
            applyDehaze(got, s, nullptr, 0, 0, ProcessingVersion::BasicV5, gamut);
            const double a = std::abs(double(s));
            const double wP = s < 0 ? (1.509 * a - 0.499 * a * a) : (1.082 * a - 0.211 * a * a);
            const double pP = s < 0 ? (0.864 - 0.501 * a) : (1.211 - 0.075 * a);
            for (size_t i = 0; i < cnt; ++i) {
                const double hv = std::clamp(slRef[i] * guide[i] + icRef[i], 0.0, 1.0);
                const double tv = std::max(1.0 - wP * std::pow(std::max(hv, 1e-6), pP), 0.06);
                const double kv = s < 0 ? tv : (1.0 / tv);
                std::array<double, 3> ppOut;
                for (int c = 0; c < 3; ++c) ppOut[c] = std::max(0.0, A[c] + (P[i][c] - A[c]) * kv);
                const auto linOut = matMul64({dec64(ppOut[0]), dec64(ppOut[1]), dec64(ppOut[2])}, fromPP);
                const std::array<double, 3> ref{
                    enc64(std::clamp(linOut[0], 0.0, 1.0)),
                    enc64(std::clamp(linOut[1], 0.0, 1.0)),
                    enc64(std::clamp(linOut[2], 0.0, 1.0))};
                const RGB g = got.pixels[i];
                maxErr = std::max(maxErr, std::max({std::abs(g.r - ref[0]), std::abs(g.g - ref[1]), std::abs(g.b - ref[2])}));
            }
        }
        std::cout << "dehaze v5 binary64 reference maxErr (gamut=" << int(gamut) << ")=" << maxErr << '\n';
        require(maxErr <= 1e-4, "BasicV5 dehaze must match independent binary64 reference within 1e-4");
    }

    // 2. Pure black stays pure black at s < 0 (<= 1 DN); grayscale ramp monotone at s = +/-1;
    // degenerate/extreme shapes finite; extended out-of-gamut pixels processed; s == 0 byte-identical.
    for (float s : {-1.0f, -0.5f, -0.25f}) {
        ImageData allBlack(64, 64);
        std::fill(allBlack.pixels.begin(), allBlack.pixels.end(), RGB(0.0f, 0.0f, 0.0f));
        applyDehaze(allBlack, s, nullptr, 0, 0, ProcessingVersion::BasicV5);
        for (const RGB& p : allBlack.pixels) {
            require(std::max({p.r, p.g, p.b}) * 255.0f <= 1.0f, "BasicV5 all-black must stay <= 1 DN at s < 0");
        }
        ImageData halfBlack(128, 64);
        for (int y = 0; y < 64; ++y) for (int x = 0; x < 128; ++x)
            halfBlack.at(x, y) = (x < 64) ? RGB(0.0f, 0.0f, 0.0f) : RGB(0.50f, 0.55f, 0.60f);
        applyDehaze(halfBlack, s, nullptr, 0, 0, ProcessingVersion::BasicV5);
        for (int y = 12; y < 52; ++y) for (int x = 0; x < 44; ++x) {
            const RGB p = halfBlack.at(x, y);
            require(std::lround(std::max({p.r, p.g, p.b}) * 255.0f) <= 1, "BasicV5 pure black interior must stay <= 1 DN at s < 0");
        }
    }
    for (float s : {-1.0f, 1.0f}) {
        ImageData ramp(512, 32);
        for (int y = 0; y < 32; ++y) for (int x = 0; x < 512; ++x) {
            const float v = float(x) / 511.0f;
            ramp.at(x, y) = RGB(v, v, v);
        }
        applyDehaze(ramp, s, nullptr, 0, 0, ProcessingVersion::BasicV5);
        for (int x = 1; x < 512; ++x) {
            const RGB p = ramp.at(x, 16), prev = ramp.at(x - 1, 16);
            require(std::isfinite(p.r) && p.r >= prev.r - 1e-5f, "BasicV5 grayscale ramp must stay monotone at s=+/-1");
        }
    }
    for (const auto& cfg : std::vector<std::tuple<int, int, RGB>>{
             {1, 1, RGB(0.4f, 0.5f, 0.6f)}, {1, 64, RGB(0.3f, 0.6f, 0.8f)}, {64, 1, RGB(0.8f, 0.5f, 0.2f)},
             {32, 32, RGB(0.0f, 0.0f, 0.0f)}, {32, 32, RGB(1.0f, 1.0f, 1.0f)}, {32, 32, RGB(0.35f, 0.55f, 0.75f)}}) {
        ImageData img(std::get<0>(cfg), std::get<1>(cfg));
        std::fill(img.pixels.begin(), img.pixels.end(), std::get<2>(cfg));
        for (float s : {-1.0f, 1.0f}) {
            ImageData d = img;
            applyDehaze(d, s, nullptr, 0, 0, ProcessingVersion::BasicV5);
            for (const auto& px : d.pixels)
                for (float v : {px.r, px.g, px.b})
                    require(std::isfinite(v) && v >= 0.0f && v <= 1.0f, "BasicV5 degenerate inputs stay finite and [0,1]");
        }
    }
    {
        ImageData ext = synth;
        ext.at(10, 10) = RGB(-0.15f, 0.55f, 1.35f);
        ImageData z = ext;
        applyDehaze(z, 0.0f, nullptr, 0, 0, ProcessingVersion::BasicV5);
        require(std::memcmp(z.pixels.data(), ext.pixels.data(), ext.pixels.size() * sizeof(RGB)) == 0,
            "BasicV5 s == 0 must be byte-identical including extended pixels");
        ImageData pos = ext;
        applyDehaze(pos, 0.8f, nullptr, 0, 0, ProcessingVersion::BasicV5);
        const RGB ep = pos.at(10, 10);
        require(std::isfinite(ep.r) && std::isfinite(ep.g) && std::isfinite(ep.b) &&
                std::abs(ep.g - 0.55f) > 1e-3f,
            "BasicV5 must process extended out-of-gamut pixels instead of skipping them");
    }

    // 3. Thin black line halo check (2px black line on blue sky at s = +0.5):
    // outside 3px from line <= 3 DN vs no-line sky, and removing max-filter MUST fail (> 3 DN).
    {
        ImageData sky(256, 128);
        for (int y = 0; y < 128; ++y) for (int x = 0; x < 256; ++x) {
            const float t = float(y) / 127.0f;
            sky.at(x, y) = RGB(0.42f + 0.15f * t, 0.62f + 0.12f * t, 0.88f + 0.04f * t);
        }
        ImageData skyLine = sky;
        for (int x = 0; x < 256; ++x) {
            skyLine.at(x, 63) = RGB(0.0f, 0.0f, 0.0f);
            skyLine.at(x, 64) = RGB(0.0f, 0.0f, 0.0f);
        }
        ImageData outSky = sky, outLine = skyLine, outNoMax = skyLine;
        applyDehaze(outSky, 0.5f, nullptr, 0, 0, ProcessingVersion::BasicV5);
        applyDehaze(outLine, 0.5f, nullptr, 0, 0, ProcessingVersion::BasicV5);
        DehazeAnalysis noMaxAn;
        analyzeDehazeV5(outNoMax.pixels.data(), outNoMax.width, outNoMax.height, 0, 0, TargetGamut::sRGB, noMaxAn, true);
        applyDehazeWithAnalysis(outNoMax, 0.5f, noMaxAn, {});
        auto maxHaloDn = [&](const ImageData& a, const ImageData& b) {
            double mx = 0.0;
            for (int y = 0; y < 128; ++y) {
                if (y >= 60 && y <= 67) continue; // within 3px of rows 63..64
                for (int x = 0; x < 256; ++x) {
                    const RGB p = a.at(x, y), q = b.at(x, y);
                    mx = std::max(mx, double(std::max({std::abs(p.r - q.r), std::abs(p.g - q.g), std::abs(p.b - q.b)})) * 255.0);
                }
            }
            return mx;
        };
        const double haloWithMax = maxHaloDn(outLine, outSky);
        const double haloNoMax = maxHaloDn(outNoMax, outSky);
        std::cout << "thin-line halo DN: withMax=" << haloWithMax << " withoutMax=" << haloNoMax << '\n';
        require(haloWithMax <= 3.0, "BasicV5 thin black line halo outside 3px must be <= 3 DN");
        require(haloNoMax > 3.0, "BasicV5 without max-filter must fail (> 3 DN bright halo around thin black line)");
    }

    // 4. Slider continuity (s = +/-0.01 vs 0 <= 2 DN) + cache builds == 1 across drag + version/gamut switch.
    {
        ImageData smoothScene(96, 64);
        for (int y = 0; y < 64; ++y) for (int x = 0; x < 96; ++x) {
            const float u = float(x) / 95.0f, v = float(y) / 63.0f;
            smoothScene.at(x, y) = RGB(0.25f + 0.52f * v + 0.06f * u, 0.28f + 0.50f * v, 0.34f + 0.48f * v - 0.04f * u);
        }
        DehazeAnalysis cache;
        for (float s : {-0.01f, 0.01f, -0.5f, 0.5f, 1.0f}) {
            ImageData got = smoothScene;
            applyDehaze(got, s, &cache, 0, 0, ProcessingVersion::BasicV5, TargetGamut::sRGB);
            if (std::abs(s) <= 0.015f) {
                double maxDn = 0.0;
                for (size_t i = 0; i < got.pixels.size(); ++i) {
                    const RGB a = got.pixels[i], b = smoothScene.pixels[i];
                    maxDn = std::max(maxDn, double(std::max({std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b)})) * 255.0);
                }
                std::cout << "slider continuity s=" << s << " maxDn=" << maxDn << '\n';
                require(maxDn <= 2.0, "BasicV5 slider continuity at s=+/-0.01 must stay <= 2 DN");
            }
        }
        require(cache.builds == 1, "BasicV5 dehaze slider drag must build analysis exactly once");
        ImageData v4Out = smoothScene, v4Fresh = smoothScene;
        applyDehaze(v4Out, 0.5f, &cache, 0, 0, ProcessingVersion::FrontEndV4, TargetGamut::sRGB);
        applyDehaze(v4Fresh, 0.5f, nullptr, 0, 0, ProcessingVersion::FrontEndV4, TargetGamut::sRGB);
        require(cache.builds == 2 && std::memcmp(v4Out.pixels.data(), v4Fresh.pixels.data(), v4Out.pixels.size() * sizeof(RGB)) == 0,
            "v5 -> v4 switch must rebuild cache and match fresh v4 output byte-for-byte");
        ImageData p3Out = smoothScene, p3Fresh = smoothScene;
        applyDehaze(p3Out, 0.5f, &cache, 0, 0, ProcessingVersion::BasicV5, TargetGamut::DisplayP3);
        applyDehaze(p3Fresh, 0.5f, nullptr, 0, 0, ProcessingVersion::BasicV5, TargetGamut::DisplayP3);
        require(cache.builds == 3 && std::memcmp(p3Out.pixels.data(), p3Fresh.pixels.data(), p3Out.pixels.size() * sizeof(RGB)) == 0,
            "BasicV5 gamut switch must rebuild cache and match fresh DisplayP3 output byte-for-byte");
        ImageData srgbBack = smoothScene, srgbFresh = smoothScene;
        applyDehaze(srgbBack, 0.5f, &cache, 0, 0, ProcessingVersion::BasicV5, TargetGamut::sRGB);
        applyDehaze(srgbFresh, 0.5f, nullptr, 0, 0, ProcessingVersion::BasicV5, TargetGamut::sRGB);
        require(cache.builds == 4 && std::memcmp(srgbBack.pixels.data(), srgbFresh.pixels.data(), srgbBack.pixels.size() * sizeof(RGB)) == 0,
            "BasicV5 DisplayP3 -> sRGB switch must rebuild cache and match fresh output");
    }
}

static void textureV5ReferenceAndInvariants() {
    auto srgbDecD = [](double x) {
        const double a = std::abs(x);
        const double l = (a <= 0.04045) ? (a / 12.92) : std::pow((a + 0.055) / 1.055, 2.4);
        return x < 0.0 ? -l : l;
    };
    auto srgbEncD = [](double x) {
        const double a = std::abs(x);
        const double e = (a <= 0.0031308) ? (12.92 * a) : (1.055 * std::pow(a, 1.0 / 2.4) - 0.055);
        return x < 0.0 ? -e : e;
    };
    constexpr double kG = 0.1845, kW = 16.0, kD = 1.0 / 512.0, kEpsL = 0.3, kEpsC = 4.0;
    const double kK = (1.0 - kG) / kG, kC = (1.0 - kG) * std::sqrt(kG);
    const double kT = 64.0 / (64.0 + kC), kOneMinusT = kC / (64.0 + kC), kInvT = (64.0 + kC) / 64.0;
    auto unrollD = [&](double y) {
        if (y <= 0.0) return 0.0;
        if (y >= 1.0) return kW;
        const double t = y * kT;
        const double denom = kOneMinusT + kT * (1.0 - y);
        return std::min(kG * std::pow((kK * t) / denom, 2.0 / 3.0), kW);
    };
    auto recompressD = [&](double u) {
        if (u <= 0.0) return 0.0;
        if (u >= kW) return 1.0;
        const double u15 = std::pow(u, 1.5);
        return std::min((u15 * kInvT) / (u15 + kC), 1.0);
    };
    auto runRefDouble = [&](const ImageData& src, float amount, int origW, int origH, TargetGamut tg) -> ImageData {
        const auto grid = resolveTextureV5GridParams(src.width, src.height, origW, origH);
        if (!grid.active || amount == 0.0f) return src;
        const int W = src.width, H = src.height, s = grid.s, q = grid.q;
        const int gw = (W + s - 1) / s, gh = (H + s - 1) / s;
        const auto& toPP = targetToProPhotoMatrix(tg);
        const auto& fromPP = proPhotoToTargetMatrix(tg);
        std::vector<double> lImg(size_t(W) * H), c1Img(size_t(W) * H), c2Img(size_t(W) * H);
        for (int i = 0; i < W * H; ++i) {
            const double lr = srgbDecD(src.pixels[i].r), lg = srgbDecD(src.pixels[i].g), lb = srgbDecD(src.pixels[i].b);
            double pp[3];
            for (int ch = 0; ch < 3; ++ch) {
                pp[ch] = std::max(0.0, double(toPP[ch][0]) * lr + double(toPP[ch][1]) * lg + double(toPP[ch][2]) * lb);
            }
            const double u[3]{unrollD(pp[0]), unrollD(pp[1]), unrollD(pp[2])};
            const double yLum = 0.288 * u[0] + 0.712 * u[1];
            lImg[i] = std::log2((yLum + kD) / kG);
            const double lgG = std::log2(u[1] + kD);
            c1Img[i] = std::log2(u[0] + kD) - lgG;
            c2Img[i] = std::log2(u[2] + kD) - lgG;
        }
        std::vector<std::array<double, 5>> ds(size_t(gw) * gh, {0, 0, 0, 0, 0});
        for (int gy = 0; gy < gh; ++gy) {
            for (int gx = 0; gx < gw; ++gx) {
                std::array<double, 5> acc{0, 0, 0, 0, 0};
                for (int dy = 0; dy < s; ++dy) {
                    const int py = std::clamp(gy * s + dy, 0, H - 1);
                    for (int dx = 0; dx < s; ++dx) {
                        const int px = std::clamp(gx * s + dx, 0, W - 1);
                        const size_t idx = size_t(py) * W + px;
                        const double L = lImg[idx], c1 = c1Img[idx], c2 = c2Img[idx];
                        acc[0] += L; acc[1] += L * L;
                        acc[2] += c1; acc[3] += c2; acc[4] += c1 * c1 + c2 * c2;
                    }
                }
                for (double& v : acc) v /= double(s * s);
                ds[size_t(gy) * gw + gx] = acc;
            }
        }
        auto boxNearest = [&](const std::vector<double>& in) {
            std::vector<double> tmp(size_t(gw) * gh, 0.0), out(size_t(gw) * gh, 0.0);
            const double inv = 1.0 / double(2 * q + 1);
            for (int y = 0; y < gh; ++y)
                for (int x = 0; x < gw; ++x) {
                    double sum = 0.0;
                    for (int k = -q; k <= q; ++k) sum += in[size_t(y) * gw + std::clamp(x + k, 0, gw - 1)];
                    tmp[size_t(y) * gw + x] = sum * inv;
                }
            for (int y = 0; y < gh; ++y)
                for (int x = 0; x < gw; ++x) {
                    double sum = 0.0;
                    for (int k = -q; k <= q; ++k) sum += tmp[size_t(std::clamp(y + k, 0, gh - 1)) * gw + x];
                    out[size_t(y) * gw + x] = sum * inv;
                }
            return out;
        };
        std::vector<double> chBuf(size_t(gw) * gh);
        std::array<std::vector<double>, 5> mDs;
        for (int k = 0; k < 5; ++k) {
            for (size_t i = 0; i < chBuf.size(); ++i) chBuf[i] = ds[i][k];
            mDs[k] = boxNearest(chBuf);
        }
        std::array<std::vector<double>, 5> abIn;
        for (int k = 0; k < 5; ++k) abIn[k].resize(size_t(gw) * gh);
        for (size_t i = 0; i < chBuf.size(); ++i) {
            const double mL = mDs[0][i], mL2 = mDs[1][i], m1 = mDs[2][i], m2 = mDs[3][i], mSq = mDs[4][i];
            const double vL = std::max(0.0, mL2 - mL * mL);
            const double aL = vL / (vL + kEpsL);
            const double vC = std::max(0.0, mSq - m1 * m1 - m2 * m2);
            const double aC = vC / (vC + kEpsC);
            abIn[0][i] = aL;
            abIn[1][i] = (1.0 - aL) * mL;
            abIn[2][i] = aC;
            abIn[3][i] = (1.0 - aC) * m1;
            abIn[4][i] = (1.0 - aC) * m2;
        }
        std::array<std::vector<double>, 5> F;
        for (int k = 0; k < 5; ++k) F[k] = boxNearest(abIn[k]);
        const double tAbs = std::abs(double(amount));
        const double gain = amount > 0.0f ? (1.273 * tAbs - 0.501 * tAbs * tAbs) : -(1.026 * tAbs - 0.356 * tAbs * tAbs);
        ImageData out(W, H);
        for (int y = 0; y < H; ++y) {
            const double fy = std::clamp((y + 0.5) / s - 0.5, 0.0, double(gh - 1));
            const int y0 = int(std::floor(fy)), y1 = std::min(y0 + 1, gh - 1);
            const double ty = fy - y0;
            for (int x = 0; x < W; ++x) {
                const double fx = std::clamp((x + 0.5) / s - 0.5, 0.0, double(gw - 1));
                const int x0 = int(std::floor(fx)), x1 = std::min(x0 + 1, gw - 1);
                const double tx = fx - x0;
                auto bilerp = [&](const std::vector<double>& f) {
                    return f[size_t(y0) * gw + x0] * (1 - tx) * (1 - ty) +
                           f[size_t(y0) * gw + x1] * tx * (1 - ty) +
                           f[size_t(y1) * gw + x0] * (1 - tx) * ty +
                           f[size_t(y1) * gw + x1] * tx * ty;
                };
                const size_t idx = size_t(y) * W + x;
                const double L = lImg[idx], c1 = c1Img[idx], c2 = c2Img[idx];
                const double aL = bilerp(F[0]), bL = bilerp(F[1]);
                const double aC = bilerp(F[2]), b1 = bilerp(F[3]), b2 = bilerp(F[4]);
                const double Lp = L + gain * (L - aL * L - bL);
                const double k1 = std::exp2(c1 + gain * (c1 - aC * c1 - b1));
                const double k2 = std::exp2(c2 + gain * (c2 - aC * c2 - b2));
                const double yp = std::max(0.0, kG * std::exp2(Lp) - kD);
                const double kk = (yp + kD) / (0.288 * k1 + 0.712);
                const double ppOut[3]{
                    recompressD(std::max(0.0, kk * k1 - kD)),
                    recompressD(std::max(0.0, kk - kD)),
                    recompressD(std::max(0.0, kk * k2 - kD))};
                const RGB& e = src.pixels[idx];
                const bool bounded = (e.r >= 0.0f && e.r <= 1.0f && e.g >= 0.0f && e.g <= 1.0f && e.b >= 0.0f && e.b <= 1.0f);
                double linOut[3];
                for (int ch = 0; ch < 3; ++ch) {
                    linOut[ch] = double(fromPP[ch][0]) * ppOut[0] + double(fromPP[ch][1]) * ppOut[1] + double(fromPP[ch][2]) * ppOut[2];
                    if (bounded) linOut[ch] = std::clamp(linOut[ch], 0.0, 1.0);
                }
                RGB px(float(srgbEncD(linOut[0])), float(srgbEncD(linOut[1])), float(srgbEncD(linOut[2])));
                if (bounded) px = RGB(std::clamp(px.r, 0.0f, 1.0f), std::clamp(px.g, 0.0f, 1.0f), std::clamp(px.b, 0.0f, 1.0f));
                out.pixels[idx] = px;
            }
        }
        return out;
    };

    // 1. Synthetic test chart: stripes (2/5/18/50px), sharp step edge, pure black, pure white, flat patch, colored thin bars.
    const int W = 256, H = 192;
    ImageData chart(W, H);
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            RGB p(0.45f, 0.45f, 0.45f);
            if (y < 48) {
                const int period = (x < 64) ? 2 : (x < 128 ? 5 : (x < 192 ? 18 : 50));
                const float v = ((x % period) < (period / 2)) ? 0.65f : 0.28f;
                p = RGB(v, v, v);
            } else if (y < 96) {
                p = (x < 128) ? RGB(0.12f, 0.12f, 0.12f) : RGB(0.88f, 0.88f, 0.88f); // sharp step edge
            } else if (y < 144) {
                if (x < 64) p = RGB(0.0f, 0.0f, 0.0f);       // pure black
                else if (x < 128) p = RGB(1.0f, 1.0f, 1.0f); // pure white
                else if (x < 192) p = RGB(0.52f, 0.44f, 0.38f); // flat color patch
                else {
                    const int m = x % 6;
                    p = (m < 2) ? RGB(0.85f, 0.18f, 0.14f) : ((m < 4) ? RGB(0.16f, 0.78f, 0.25f) : RGB(0.15f, 0.30f, 0.88f));
                }
            } else {
                const float u = float(x) / float(W - 1);
                p = RGB(0.20f + 0.60f * u, 0.35f + 0.30f * std::sin(u * 12.0f), 0.75f - 0.50f * u);
            }
            chart.at(x, y) = p;
        }
    }

    // Amount == 0 bit-exact + R < 0.5 skip bit-exact.
    {
        ImageData z = chart;
        applyTextureV5(z, 0.0f, W, H, {}, TargetGamut::sRGB, nullptr);
        require(std::memcmp(z.pixels.data(), chart.pixels.data(), z.pixels.size() * sizeof(RGB)) == 0,
            "BasicV5 texture amount=0 must be bit-identical");
        ImageData tiny = chart;
        applyTextureV5(tiny, 1.0f, 16000, 12000, {}, TargetGamut::sRGB, nullptr); // R ~ 0.256 < 0.5
        require(std::memcmp(tiny.pixels.data(), chart.pixels.data(), tiny.pixels.size() * sizeof(RGB)) == 0,
            "BasicV5 texture with R < 0.5 must skip bit-identically");
    }

    for (TargetGamut tg : {TargetGamut::sRGB, TargetGamut::DisplayP3}) {
        TextureV5Field cache;
        double maxErrAll = 0.0;
        for (float amt : {-1.0f, -0.5f, -0.25f, 0.25f, 0.5f, 1.0f}) {
            ImageData got = chart;
            applyTextureV5(got, amt, W, H, {}, tg, &cache);
            const ImageData ref = runRefDouble(chart, amt, W, H, tg);
            double maxErr = 0.0;
            for (size_t i = 0; i < got.pixels.size(); ++i) {
                const RGB a = got.pixels[i], b = ref.pixels[i];
                maxErr = std::max(maxErr, double(std::max({std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b)})));
            }
            maxErrAll = std::max(maxErrAll, maxErr);
            require(maxErr <= 1e-3, "BasicV5 texture must match double-precision reference <= 1e-3");
            // Sharp edge overshoot must not exceed reference + 1e-3.
            if (amt > 0.0f) {
                double gotOver = 0.0, refOver = 0.0;
                for (int y = 60; y < 84; ++y) {
                    for (int x = 100; x < 156; ++x) {
                        const float baseV = (x < 128) ? 0.12f : 0.88f;
                        gotOver = std::max(gotOver, double(std::max(0.0f, (x < 128) ? (baseV - got.at(x, y).r) : (got.at(x, y).r - baseV))));
                        refOver = std::max(refOver, double(std::max(0.0f, (x < 128) ? (baseV - ref.at(x, y).r) : (ref.at(x, y).r - baseV))));
                    }
                }
                require(gotOver <= refOver + 1e-3, "BasicV5 texture step-edge overshoot must not exceed reference");
            }
        }
        std::cout << "BasicV5 texture ref gamut=" << int(tg) << " maxErr=" << maxErrAll << " cacheBuilds=" << cache.builds << '\n';
        require(cache.builds == 1, "BasicV5 texture slider drag must build field once");
        // Flat color patch unchanged (<= 0.5 DN) and pure black stays pure black.
        for (const RGB flatCol : {RGB(0.52f, 0.44f, 0.38f), RGB(0.18f, 0.18f, 0.18f), RGB(0.0f, 0.0f, 0.0f)}) {
            ImageData flat(128, 128);
            std::fill(flat.pixels.begin(), flat.pixels.end(), flatCol);
            for (float amt : {-1.0f, 1.0f}) {
                ImageData got = flat;
                applyTextureV5(got, amt, 128, 128, {}, tg, nullptr);
                double maxDn = 0.0;
                for (const RGB& p : got.pixels) {
                    if (flatCol.r == 0.0f && flatCol.g == 0.0f && flatCol.b == 0.0f) {
                        require(p.r == 0.0f && p.g == 0.0f && p.b == 0.0f, "BasicV5 texture pure black must remain pure black");
                    }
                    maxDn = std::max(maxDn, double(std::max({std::abs(p.r - flatCol.r), std::abs(p.g - flatCol.g), std::abs(p.b - flatCol.b)})) * 255.0);
                }
                require(maxDn <= 0.5, "BasicV5 texture flat patch must remain unchanged <= 0.5 DN");
            }
        }
    }

    // 2. Non-s-multiple ROI origin tile parity (originX=13, originY=29, s=4) <= 1 DN vs full frame.
    {
        ImageData fullOut = chart;
        applyTextureV5(fullOut, 0.8f, W, H, {}, TargetGamut::sRGB, nullptr);
        const int ox = 13, oy = 29, tw = 160, th = 120;
        ImageData tileImg(tw, th);
        for (int y = 0; y < th; ++y)
            for (int x = 0; x < tw; ++x) tileImg.at(x, y) = chart.at(ox + x, oy + y);
        SubRectMap roi;
        roi.fullWidth = W; roi.fullHeight = H;
        roi.sourceX0 = ox; roi.sourceY0 = oy;
        roi.sourceSpanX = tw; roi.sourceSpanY = th;
        applyTextureV5(tileImg, 0.8f, W, H, roi, TargetGamut::sRGB, nullptr);
        const auto grid = resolveTextureV5GridParams(W, H, W, H);
        const int margin = grid.haloPx() + grid.s;
        double maxTileDn = 0.0;
        for (int y = margin; y < th - margin; ++y) {
            for (int x = margin; x < tw - margin; ++x) {
                const RGB a = tileImg.at(x, y), b = fullOut.at(ox + x, oy + y);
                maxTileDn = std::max(maxTileDn, double(std::max({std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b)})) * 255.0);
            }
        }
        std::cout << "BasicV5 texture non-s-multiple tile (13,29) maxDN=" << maxTileDn << '\n';
        require(maxTileDn <= 1.0, "BasicV5 texture tile with non-s-multiple origin must match full image <= 1 DN");
    }

    // 3. Banded streaming (cache==nullptr, H=640 > 512) vs full single-field apply <= 1 DN.
    {
        ImageData tall(128, 640);
        for (int y = 0; y < 640; ++y)
            for (int x = 0; x < 128; ++x) {
                const float s1 = 0.5f + 0.3f * std::sin(x * 0.45f) * std::cos(y * 0.35f);
                const float s2 = 0.5f + 0.25f * std::sin((x + y) * 0.17f);
                tall.at(x, y) = RGB(std::clamp(s1, 0.05f, 0.95f), std::clamp(s2, 0.05f, 0.95f), std::clamp(0.5f * (s1 + s2), 0.05f, 0.95f));
            }
        ImageData streamed = tall, fullField = tall;
        applyTextureV5(streamed, 0.75f, 128, 640, {}, TargetGamut::sRGB, nullptr);
        TextureV5Field f;
        applyTextureV5(fullField, 0.75f, 128, 640, {}, TargetGamut::sRGB, &f);
        double maxStreamDn = 0.0;
        for (size_t i = 0; i < streamed.pixels.size(); ++i) {
            const RGB a = streamed.pixels[i], b = fullField.pixels[i];
            maxStreamDn = std::max(maxStreamDn, double(std::max({std::abs(a.r - b.r), std::abs(a.g - b.g), std::abs(a.b - b.b)})) * 255.0);
        }
        std::cout << "BasicV5 texture streaming vs full-field maxDN=" << maxStreamDn << '\n';
        require(maxStreamDn <= 1.0, "BasicV5 texture streaming strips must match full field <= 1 DN");
    }

    // 4. Gray image stays gray (<= 0.5 DN channel spread) across stripes, step edges, and gradients.
    {
        ImageData gray(160, 128);
        for (int y = 0; y < 128; ++y) {
            for (int x = 0; x < 160; ++x) {
                float v = 0.5f;
                if (y < 40) v = ((x % 6) < 3) ? 0.72f : 0.24f;
                else if (y < 84) v = (x < 80) ? 0.10f : 0.90f;
                else v = 0.05f + 0.90f * (float(x) / 159.0f);
                gray.at(x, y) = RGB(v, v, v);
            }
        }
        double maxSpreadDn = 0.0;
        for (float amt : {-1.0f, -0.5f, 0.5f, 1.0f}) {
            ImageData got = gray;
            applyTextureV5(got, amt, 160, 128, {}, TargetGamut::sRGB, nullptr);
            for (const RGB& p : got.pixels) {
                const double spread = (std::max({p.r, p.g, p.b}) - std::min({p.r, p.g, p.b})) * 255.0;
                maxSpreadDn = std::max(maxSpreadDn, spread);
            }
        }
        std::cout << "BasicV5 texture gray invariance maxSpreadDN=" << maxSpreadDn << '\n';
        require(maxSpreadDn <= 0.5, "BasicV5 texture gray image must stay gray <= 0.5 DN");
    }

    // 5. Iso-luminance color stripes: flat ProPhoto luminance y=0.25, only C1/C2 oscillating (6px period).
    // Verify chroma contrast scales by (1 + G) for small-variance chroma stripes.
    {
        const int cw = 192, ch = 96;
        ImageData iso(cw, ch);
        const auto& fromPP = proPhotoToTargetMatrix(TargetGamut::sRGB);
        auto makeIsoPixel = [&](double c1, double c2) {
            const double yLum = 0.25;
            const double k1 = std::exp2(c1), k2 = std::exp2(c2);
            const double kk = (yLum + kD) / (0.288 * k1 + 0.712);
            const double pp[3]{
                recompressD(std::max(0.0, kk * k1 - kD)),
                recompressD(std::max(0.0, kk - kD)),
                recompressD(std::max(0.0, kk * k2 - kD))};
            double lin[3];
            for (int i = 0; i < 3; ++i)
                lin[i] = std::clamp(double(fromPP[i][0]) * pp[0] + double(fromPP[i][1]) * pp[1] + double(fromPP[i][2]) * pp[2], 0.0, 1.0);
            return RGB(float(srgbEncD(lin[0])), float(srgbEncD(lin[1])), float(srgbEncD(lin[2])));
        };
        const RGB pxHi = makeIsoPixel(+0.18, -0.14);
        const RGB pxLo = makeIsoPixel(-0.18, +0.14);
        for (int y = 0; y < ch; ++y)
            for (int x = 0; x < cw; ++x)
                iso.at(x, y) = ((x % 6) < 3) ? pxHi : pxLo;
        const auto& toPP = targetToProPhotoMatrix(TargetGamut::sRGB);
        auto measureC1 = [&](const RGB& p) {
            const double lr = srgbDecD(p.r), lg = srgbDecD(p.g), lb = srgbDecD(p.b);
            const double pr = std::max(0.0, double(toPP[0][0]) * lr + double(toPP[0][1]) * lg + double(toPP[0][2]) * lb);
            const double pg = std::max(0.0, double(toPP[1][0]) * lr + double(toPP[1][1]) * lg + double(toPP[1][2]) * lb);
            return std::log2(unrollD(pr) + kD) - std::log2(unrollD(pg) + kD);
        };
        const double baseDelta = measureC1(pxHi) - measureC1(pxLo);
        for (float amt : {-1.0f, -0.5f, 0.5f, 1.0f}) {
            ImageData got = iso;
            applyTextureV5(got, amt, cw, ch, {}, TargetGamut::sRGB, nullptr);
            double sumHi = 0.0, sumLo = 0.0; int nHi = 0, nLo = 0;
            for (int x = 48; x < cw - 48; ++x) {
                const double c1 = measureC1(got.at(x, ch / 2));
                if ((x % 6) < 3) { sumHi += c1; ++nHi; } else { sumLo += c1; ++nLo; }
            }
            const double ratio = (sumHi / nHi - sumLo / nLo) / baseDelta;
            const double expected = 1.0 + double(textureV5Gain(amt));
            const double relErr = std::abs(ratio - expected) / std::max(0.1, std::abs(expected));
            std::cout << "BasicV5 texture iso-luma chroma amt=" << amt << " ratio=" << ratio
                      << " expected(1+G)=" << expected << " relErr=" << relErr << '\n';
            require(relErr <= 0.05, "BasicV5 texture iso-luma color stripe contrast must follow 1+G");
        }
    }

    // 6. Strong color edge: no color fringe exceeding double-precision reference.
    {
        const int ew = 160, eh = 96;
        ImageData edge(ew, eh);
        for (int y = 0; y < eh; ++y)
            for (int x = 0; x < ew; ++x)
                edge.at(x, y) = (x < ew / 2) ? RGB(0.85f, 0.22f, 0.20f) : RGB(0.18f, 0.72f, 0.82f);
        for (float amt : {-1.0f, 0.5f, 1.0f}) {
            ImageData got = edge;
            applyTextureV5(got, amt, ew, eh, {}, TargetGamut::sRGB, nullptr);
            const ImageData ref = runRefDouble(edge, amt, ew, eh, TargetGamut::sRGB);
            double maxGotDev = 0.0, maxRefDev = 0.0, maxDiff = 0.0;
            for (int y = 24; y < eh - 24; ++y) {
                for (int x = 24; x < ew - 24; ++x) {
                    const RGB base = edge.at(x, y), g = got.at(x, y), r = ref.at(x, y);
                    maxGotDev = std::max(maxGotDev, double(std::max({std::abs(g.r - base.r), std::abs(g.g - base.g), std::abs(g.b - base.b)})));
                    maxRefDev = std::max(maxRefDev, double(std::max({std::abs(r.r - base.r), std::abs(r.g - base.g), std::abs(r.b - base.b)})));
                    maxDiff = std::max(maxDiff, double(std::max({std::abs(g.r - r.r), std::abs(g.g - r.g), std::abs(g.b - r.b)})));
                }
            }
            require(maxDiff <= 1e-3 && maxGotDev <= maxRefDev + 1e-3,
                "BasicV5 texture strong color edge fringe must not exceed reference");
        }
    }
}

int main() {
    try { identityAndRange(); clarityScaleAndProtection(); hazeDirectionAndCache();smoothSkyNoise();extendedWorkingContinuity();scaleCacheAndGradients();coloredHighlightHeadroom();referenceVectors();viewportScaleAndThreads();dehazeV5ReferenceAndInvariants();textureV5ReferenceAndInvariants();
        std::cout << "Atmosphere controls tests passed\n"; return 0;
    } catch(const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
