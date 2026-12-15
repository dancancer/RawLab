/*
 * Banded, memory-bounded AAHD derived from LibRaw 0.22.2
 * src/demosaic/aahd_demosaic.cpp (Copyright 2013 Anton Petrusevich).
 * Available under LGPL-2.1 or CDDL-1.0, as with the original LibRaw source.
 *
 * Spliced into aahd_demosaic.cpp after struct AAHD; reuses its pixel types,
 * thresholds, direction flags, YUV coefficients and gamma table.
 */
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <memory>
#include <mutex>
#include <vector>

namespace rawlab_aahd
{

/*
 * 条带几何只取决于图像高度，与 worker 数无关，因此 1、2、4、N 个 worker 输出一致。
 * 每条带核心 kCoreRows 行，上方读 kHaloAbove 行、下方读 kHaloBelow 行原始数据，
 * 只把核心行写回 image。
 *
 * 各趟相对“输出行”的读/散射范围（行数，列方向整行处理不受限）：
 *   hide_hots        读 ±2；按行主序原地改写，读上方已改写的行（链式，见下）
 *   make_ahd_greens  读 ±2（竖直方向的 kc 与 ±1 的绿色）
 *   make_ahd_rb_hv   读 ±1
 *   make_ahd_rb_last 读 ±1（8 邻域）
 *   YUV              逐点
 *   homo 散射        像素 q 向 q±1..q±3 散射；对行 r 的计数读 YUV 行 r-4..r+4
 *   方向判定         homo 3x3（±1，故 YUV ±5）与 yuv[1] ±2
 *   refine 第 1、2 趟 各读 ±1（棋盘格，互不读本趟写入）
 *   refine 第 3 趟    读 ±1；按行主序原地改写，读上方已改写的行（链式）
 *   combine          逐点
 * 合计：输出行依赖原始行 ±14（2+2+1+1+4+1+1+1+1）。
 *
 * 下边界结构上精确：原地两趟只读下方“尚未改写”的原值，误差向上至多传 14 行。
 * 上边界另有链式传播：hide_hots 的坏点替换与 refine 第 3 趟的翻转会沿行主序向下
 * 级联，理论上无界；每一环都要求一个被判定为热/死像素（亮度相差 16 倍）或一次
 * 四邻域全部反向的翻转。上方 32 行在结构需要的 14 行之外留出 18 行，即至少
 * 9 个相连的坏点替换或 18 次相连的翻转才会改变核心行。实测（2000x600、32 行条带、
 * 每种场景 100 个种子）：上光晕 14 行在 5/100 个种子出现差异，15 行起未见；下光晕
 * 11 行仍有少数差异，12 行起未见。
 *
 * 结果与“上游单线程 + evaluate 中 64 位平方和修正”逐位相同（见 sq 处注释）。
 */
#ifndef RAWLAB_AAHD_HALO_ABOVE
#define RAWLAB_AAHD_HALO_ABOVE 32
#endif
#ifndef RAWLAB_AAHD_HALO_BELOW
#define RAWLAB_AAHD_HALO_BELOW 16
#endif
constexpr int kCoreRows = 256;
constexpr int kHaloAbove = RAWLAB_AAHD_HALO_ABOVE;
constexpr int kHaloBelow = RAWLAB_AAHD_HALO_BELOW;
static_assert(kHaloAbove >= 0 && kHaloAbove <= kCoreRows, "halo must stay inside one neighbour band");
static_assert(kHaloBelow >= 0 && kHaloBelow <= kCoreRows, "halo must stay inside one neighbour band");

// 仅供测试：rawlab_libraw_set_aahd_core_rows 改变核心行数。不小于图像高度时整幅图
// 只有一个条带，用作多条带结果的对照；0 恢复 kCoreRows。
std::atomic<int> gCoreRowsOverride{0};
inline int core_rows()
{
  const int rows = gCoreRowsOverride.load(std::memory_order_acquire);
  return rows > 0 ? rows : kCoreRows;
}

/*
 * 条带内按行流水：第 t 步装载行 t，各趟处理 t - lag 行。lag 保证每趟只读到
 * 上游此刻已算完、且后续趟尚未改写的值，结果与“整趟跑完再跑下一趟”相同。
 */
constexpr int kLagHide = 2;     // 读到 t
constexpr int kLagGreens = 4;   // hide 已到 t-2
constexpr int kLagRbHv = 5;
constexpr int kLagRbLast = 6;
constexpr int kLagYuv = 6;
constexpr int kLagScatter = 9;  // 读 YUV 到 t-6
constexpr int kLagDecide = 13;  // homo 行 t-12 已收齐 t-15..t-9 的散射
constexpr int kLagRefine1 = 14;
constexpr int kLagRefine2 = 15;
constexpr int kLagRefine3 = 16; // 读第 2 趟的下一行
constexpr int kLagCombine = 16;
constexpr int kMargin = AAHD::nr_margin;
// 第 t 步最低访问行为 t-17（第 3 趟读上一行）；滑动窗口平移时保留 20 行。
constexpr int kKeepRows = 20;
constexpr int kWindowRows = 48;
static_assert(kKeepRows > kLagRefine3, "window keeps every row still read");
static_assert(kWindowRows > kKeepRows + kMargin, "window must advance after a shift");

struct Shared
{
  LibRaw *libraw;
  int iwidth, iheight, nr_width;
  ushort channel_maximum[3], channel_minimum[3];
  float yuv_cam[3][3];
};

// 与上游相同的单次分配：两份 ushort3、两份 int3、ndir 与两份 homo。
struct Window
{
  explicit Window(int nr_width)
  {
    const size_t cells = size_t(kWindowRows) * nr_width;
    storage = calloc(cells, sizeof(ushort3) * 2 + sizeof(int3) * 2 + 3);
    if (!storage)
      return;
    rgb_ahd[0] = static_cast<ushort3 *>(storage);
    rgb_ahd[1] = rgb_ahd[0] + cells;
    yuv[0] = reinterpret_cast<int3 *>(rgb_ahd[1] + cells);
    yuv[1] = yuv[0] + cells;
    ndir = reinterpret_cast<char *>(yuv[1] + cells);
    homo[0] = ndir + cells;
    homo[1] = homo[0] + cells;
  }
  ~Window() { free(storage); }
  Window(const Window &) = delete;
  Window &operator=(const Window &) = delete;

  void *storage = nullptr;
  ushort3 *rgb_ahd[2] = {nullptr, nullptr};
  int3 *yuv[2] = {nullptr, nullptr};
  char *ndir = nullptr, *homo[2] = {nullptr, nullptr};
};

class Band
{
public:
  Band(const Shared &shared, Window &window, int core0, int core1,
       const ushort *haloAbove, const ushort *haloBelow)
      : libraw(*shared.libraw), nr_width(shared.nr_width),
        iwidth(shared.iwidth), core0(core0), core1(core1),
        in0(MAX(0, core0 - kHaloAbove)),
        in1(MIN(shared.iheight, core1 + kHaloBelow)), base(in0 - kMargin),
        haloAbove(haloAbove), haloBelow(haloBelow)
  {
    rgb_ahd[0] = window.rgb_ahd[0];
    rgb_ahd[1] = window.rgb_ahd[1];
    yuv[0] = window.yuv[0];
    yuv[1] = window.yuv[1];
    ndir = window.ndir;
    homo[0] = window.homo[0];
    homo[1] = window.homo[1];
    memcpy(channel_maximum, shared.channel_maximum, sizeof channel_maximum);
    memcpy(channel_minimum, shared.channel_minimum, sizeof channel_minimum);
    memcpy(yuv_cam, shared.yuv_cam, sizeof yuv_cam);
  }

  void run()
  {
    // 条带外的行与上游的 4 行边距一样置零、不参与任何一趟。
    for (int g = in0 - kMargin; g < in0; ++g)
      load(g);
    for (int t = in0; t < in1 + kLagCombine; ++t)
    {
      if (t - base >= kWindowRows)
        shift(t);
      if (t < in1 + kMargin)
        load(t);
      if (inside(t - kLagHide))
        hide_hots(t - kLagHide);
      if (inside(t - kLagGreens))
        make_ahd_gline(t - kLagGreens);
      if (inside(t - kLagRbHv))
        make_ahd_rb_hv(t - kLagRbHv);
      if (inside(t - kLagRbLast))
        make_ahd_rb_last(t - kLagRbLast);
      if (inside(t - kLagYuv))
        make_yuv(t - kLagYuv);
      if (inside(t - kLagScatter))
        evaluate_homo(t - kLagScatter);
      if (inside(t - kLagDecide))
        evaluate_dirs(t - kLagDecide);
      if (inside(t - kLagRefine1))
        refine_hv_dirs(t - kLagRefine1, (t - kLagRefine1) & 1);
      if (inside(t - kLagRefine2))
        refine_hv_dirs(t - kLagRefine2, ((t - kLagRefine2) & 1) ^ 1);
      if (inside(t - kLagRefine3))
        refine_ihv_dirs(t - kLagRefine3);
      const int out = t - kLagCombine;
      if (out >= core0 && out < core1)
        combine_line(out);
    }
  }

private:
  enum
  {
    HVSH = AAHD::HVSH,
    HOR = AAHD::HOR,
    VER = AAHD::VER,
    HORSH = AAHD::HORSH,
    VERSH = AAHD::VERSH,
    HOT = AAHD::HOT
  };
  static const int Thot = AAHD::Thot;
  static const int Tdead = AAHD::Tdead;
  static const int OverFraction = AAHD::OverFraction;

  LibRaw &libraw;
  const int nr_width, iwidth;
  const int core0, core1, in0, in1;
  int base; // 窗口第 0 行对应的全局行
  const ushort *const haloAbove;
  const ushort *const haloBelow;
  ushort3 *rgb_ahd[2];
  int3 *yuv[2];
  char *ndir, *homo[2];
  ushort channel_maximum[3], channel_minimum[3];
  float yuv_cam[3][3];

  bool inside(int g) const { return g >= in0 && g < in1; }
  int row_offset(int g) const { return (g - base) * nr_width; }
  inline int nr_offset(int row, int col) const { return (row * nr_width + col); }

  int inline Y(ushort3 &rgb) noexcept
  {
    return int(yuv_cam[0][0] * rgb[0] + yuv_cam[0][1] * rgb[1] +
               yuv_cam[0][2] * rgb[2]);
  }
  int inline U(ushort3 &rgb) noexcept
  {
    return int(yuv_cam[1][0] * rgb[0] + yuv_cam[1][1] * rgb[1] +
               yuv_cam[1][2] * rgb[2]);
  }
  int inline V(ushort3 &rgb) noexcept
  {
    return int(yuv_cam[2][0] * rgb[0] + yuv_cam[2][1] * rgb[1] +
               yuv_cam[2][2] * rgb[2]);
  }

  void shift(int t)
  {
    const int from = row_offset(t - kKeepRows);
    const size_t cells = size_t(kKeepRows) * nr_width;
    memmove(rgb_ahd[0], rgb_ahd[0] + from, cells * sizeof(ushort3));
    memmove(rgb_ahd[1], rgb_ahd[1] + from, cells * sizeof(ushort3));
    memmove(yuv[0], yuv[0] + from, cells * sizeof(int3));
    memmove(yuv[1], yuv[1] + from, cells * sizeof(int3));
    memmove(ndir, ndir + from, cells);
    memmove(homo[0], homo[0] + from, cells);
    memmove(homo[1], homo[1] + from, cells);
    base = t - kKeepRows;
  }

  // 对应上游构造函数中的逐行复制；统计量已在整幅图上算好。
  void load(int g)
  {
    const int row = row_offset(g);
    memset(rgb_ahd[0] + row, 0, nr_width * sizeof(ushort3));
    memset(rgb_ahd[1] + row, 0, nr_width * sizeof(ushort3));
    memset(yuv[0] + row, 0, nr_width * sizeof(int3));
    memset(yuv[1] + row, 0, nr_width * sizeof(int3));
    memset(ndir + row, 0, nr_width);
    memset(homo[0] + row, 0, nr_width);
    memset(homo[1] + row, 0, nr_width);
    if (!inside(g))
      return;
    int col_cache[48];
    for (int j = 0; j < 48; ++j)
    {
      int c = libraw.COLOR(g, j);
      if (c == 3)
        c = 1;
      col_cache[j] = c;
    }
    // 光晕行来自批次开始前的快照，邻带此时可能已写回这些行。
    const ushort *halo = g < core0   ? haloAbove + size_t(g - in0) * iwidth
                         : g >= core1 ? haloBelow + size_t(g - core1) * iwidth
                                      : nullptr;
    const ushort(*image)[4] = libraw.imgdata.image + size_t(g) * iwidth;
    int moff = row + kMargin;
    for (int j = 0; j < iwidth; ++j, ++moff)
    {
      int c = col_cache[j % 48];
      unsigned short d = halo ? halo[j] : image[j][c];
      if (d != 0)
        rgb_ahd[1][moff][c] = rgb_ahd[0][moff][c] = d;
    }
  }

  void hide_hots(int i)
  {
    int js = libraw.COLOR(i, 0) & 1;
    int kc = libraw.COLOR(i, js);
    int moff = row_offset(i) + kMargin + js;
    for (int j = js; j < iwidth; j += 2, moff += 2)
    {
      ushort3 *rgb = &rgb_ahd[0][moff];
      int c = rgb[0][kc];
      if ((c > rgb[2 * Pe][kc] && c > rgb[2 * Pw][kc] && c > rgb[2 * Pn][kc] &&
           c > rgb[2 * Ps][kc] && c > rgb[Pe][1] && c > rgb[Pw][1] &&
           c > rgb[Pn][1] && c > rgb[Ps][1]) ||
          (c < rgb[2 * Pe][kc] && c < rgb[2 * Pw][kc] && c < rgb[2 * Pn][kc] &&
           c < rgb[2 * Ps][kc] && c < rgb[Pe][1] && c < rgb[Pw][1] &&
           c < rgb[Pn][1] && c < rgb[Ps][1]))
      {
        int chot = c >> Thot;
        int cdead = c << Tdead;
        int avg = 0;
        for (int k = -2; k < 3; k += 2)
          for (int m = -2; m < 3; m += 2)
            if (m == 0 && k == 0)
              continue;
            else
              avg += rgb[nr_offset(k, m)][kc];
        avg /= 8;
        if (chot > avg || cdead < avg)
        {
          ndir[moff] |= HOT;
          int dh =
              ABS(rgb[2 * Pw][kc] - rgb[2 * Pe][kc]) +
              ABS(rgb[Pw][1] - rgb[Pe][1]) +
              ABS(rgb[Pw][1] - rgb[Pe][1] + rgb[2 * Pe][kc] - rgb[2 * Pw][kc]);
          int dv =
              ABS(rgb[2 * Pn][kc] - rgb[2 * Ps][kc]) +
              ABS(rgb[Pn][1] - rgb[Ps][1]) +
              ABS(rgb[Pn][1] - rgb[Ps][1] + rgb[2 * Ps][kc] - rgb[2 * Pn][kc]);
          int d;
          if (dv > dh)
            d = Pw;
          else
            d = Pn;
          rgb_ahd[1][moff][kc] = rgb[0][kc] =
              (rgb[+2 * d][kc] + rgb[-2 * d][kc]) / 2;
        }
      }
    }
    js ^= 1;
    moff = row_offset(i) + kMargin + js;
    for (int j = js; j < iwidth; j += 2, moff += 2)
    {
      ushort3 *rgb = &rgb_ahd[0][moff];
      int c = rgb[0][1];
      if ((c > rgb[2 * Pe][1] && c > rgb[2 * Pw][1] && c > rgb[2 * Pn][1] &&
           c > rgb[2 * Ps][1] && c > rgb[Pe][kc] && c > rgb[Pw][kc] &&
           c > rgb[Pn][kc ^ 2] && c > rgb[Ps][kc ^ 2]) ||
          (c < rgb[2 * Pe][1] && c < rgb[2 * Pw][1] && c < rgb[2 * Pn][1] &&
           c < rgb[2 * Ps][1] && c < rgb[Pe][kc] && c < rgb[Pw][kc] &&
           c < rgb[Pn][kc ^ 2] && c < rgb[Ps][kc ^ 2]))
      {
        int chot = c >> Thot;
        int cdead = c << Tdead;
        int avg = 0;
        for (int k = -2; k < 3; k += 2)
          for (int m = -2; m < 3; m += 2)
            if (k == 0 && m == 0)
              continue;
            else
              avg += rgb[nr_offset(k, m)][1];
        avg /= 8;
        if (chot > avg || cdead < avg)
        {
          ndir[moff] |= HOT;
          int dh =
              ABS(rgb[2 * Pw][1] - rgb[2 * Pe][1]) +
              ABS(rgb[Pw][kc] - rgb[Pe][kc]) +
              ABS(rgb[Pw][kc] - rgb[Pe][kc] + rgb[2 * Pe][1] - rgb[2 * Pw][1]);
          int dv = ABS(rgb[2 * Pn][1] - rgb[2 * Ps][1]) +
                   ABS(rgb[Pn][kc ^ 2] - rgb[Ps][kc ^ 2]) +
                   ABS(rgb[Pn][kc ^ 2] - rgb[Ps][kc ^ 2] + rgb[2 * Ps][1] -
                       rgb[2 * Pn][1]);
          int d;
          if (dv > dh)
            d = Pw;
          else
            d = Pn;
          rgb_ahd[1][moff][1] = rgb[0][1] =
              (rgb[+2 * d][1] + rgb[-2 * d][1]) / 2;
        }
      }
    }
  }

  void make_ahd_gline(int i)
  {
    int js = libraw.COLOR(i, 0) & 1;
    int kc = libraw.COLOR(i, js);
    int hvdir[2] = {Pe, Ps};
    for (int d = 0; d < 2; ++d)
    {
      int moff = row_offset(i) + kMargin + js;
      for (int j = js; j < iwidth; j += 2, moff += 2)
      {
        ushort3 *cnr;
        cnr = &rgb_ahd[d][moff];
        int h1 = 2 * cnr[-hvdir[d]][1] - int(cnr[-2 * hvdir[d]][kc] + cnr[0][kc]);
        int h2 = 2 * cnr[+hvdir[d]][1] - int(cnr[+2 * hvdir[d]][kc] + cnr[0][kc]);
        int h0 = (h1 + h2) / 4;
        int eg = cnr[0][kc] + h0;
        int min = MIN(cnr[-hvdir[d]][1], cnr[+hvdir[d]][1]);
        int max = MAX(cnr[-hvdir[d]][1], cnr[+hvdir[d]][1]);
        min -= min / OverFraction;
        max += max / OverFraction;
        if (eg < min)
          eg = min - int(sqrtf(float(min - eg)));
        else if (eg > max)
          eg = max + int(sqrtf(float(eg - max)));
        if (eg > channel_maximum[1])
          eg = channel_maximum[1];
        else if (eg < channel_minimum[1])
          eg = channel_minimum[1];
        cnr[0][1] = eg;
      }
    }
  }

  void make_ahd_rb_hv(int i)
  {
    int js = libraw.COLOR(i, 0) & 1;
    int kc = libraw.COLOR(i, js);
    js ^= 1;
    int hvdir[2] = {Pe, Ps};
    for (int j = js; j < iwidth; j += 2)
    {
      int moff = row_offset(i) + j + kMargin;
      for (int d = 0; d < 2; ++d)
      {
        ushort3 *cnr;
        cnr = &rgb_ahd[d][moff];
        int c = kc ^ (d << 1);
        int h1 = cnr[-hvdir[d]][c] - cnr[-hvdir[d]][1];
        int h2 = cnr[+hvdir[d]][c] - cnr[+hvdir[d]][1];
        int h0 = (h1 + h2) / 2;
        int eg = cnr[0][1] + h0;
        if (eg > channel_maximum[c])
          eg = channel_maximum[c];
        else if (eg < channel_minimum[c])
          eg = channel_minimum[c];
        cnr[0][c] = eg;
      }
    }
  }

  void make_ahd_rb_last(int i)
  {
    int js = libraw.COLOR(i, 0) & 1;
    int kc = libraw.COLOR(i, js);
    int dirs[2][3] = {{Pnw, Pn, Pne}, {Pnw, Pw, Psw}};
    int moff = row_offset(i) + kMargin;
    for (int j = 0; j < iwidth; j++)
    {
      for (int d = 0; d < 2; ++d)
      {
        ushort3 *cnr;
        cnr = &rgb_ahd[d][moff + j];
        int c = kc ^ 2;
        if ((j & 1) != js)
        {
          c ^= d << 1;
        }
        int bh = 0, bk = 0;
        int bgd = 0;
        for (int k = 0; k < 3; ++k)
          for (int h = 0; h < 3; ++h)
          {
            int gd =
                ABS(2 * cnr[0][1] - (cnr[+dirs[d][k]][1] + cnr[-dirs[d][h]][1])) +
                ABS(cnr[+dirs[d][k]][c] - cnr[-dirs[d][h]][c]) / 4 +
                ABS(cnr[+dirs[d][k]][c] - cnr[+dirs[d][k]][1] +
                    cnr[-dirs[d][h]][1] - cnr[-dirs[d][h]][c]) /
                    4;
            if (bgd == 0 || gd < bgd)
            {
              bgd = gd;
              bh = h;
              bk = k;
            }
          }
        int h1 = cnr[+dirs[d][bk]][c] - cnr[+dirs[d][bk]][1];
        int h2 = cnr[-dirs[d][bh]][c] - cnr[-dirs[d][bh]][1];
        int eg = cnr[0][1] + (h1 + h2) / 2;
        if (eg > channel_maximum[c])
          eg = channel_maximum[c];
        else if (eg < channel_minimum[c])
          eg = channel_minimum[c];
        cnr[0][c] = eg;
      }
    }
  }

  // 上游 evaluate_ahd 的 YUV 部分；含左右边距列，边距像素为零，结果为零。
  void make_yuv(int i)
  {
    const int first = row_offset(i);
    for (int d = 0; d < 2; ++d)
    {
      for (int k = first; k < first + nr_width; ++k)
      {
        ushort3 rgb;
        for (int c = 0; c < 3; ++c)
        {
          rgb[c] = ushort(AAHD::gammaLUT[rgb_ahd[d][k][c]]);
        }
        yuv[d][k][0] = Y(rgb);
        yuv[d][k][1] = U(rgb);
        yuv[d][k][2] = V(rgb);
      }
    }
  }

  /*
   * 上游在 int 里求色度差的平方和（evaluate_ahd 的 uvdiff 与方向判定的 gv/gh）。
   * 强色差边缘上差值超过 46341 即有符号溢出，属未定义行为，结果随编译器、优化
   * 级别和 -fwrapv 改变。这里改在 64 位里求和，比较结果在数学上正确；YUV 分量
   * 远小于 2^28（rgb_cam 元素量级在千以下），平方和不会超出 int64。
   */
  static inline int64_t sq(int64_t v) { return v * v; }
  static inline int64_t uv_distance(const int3 &a, const int3 &b)
  {
    return sq(int64_t(a[1]) - b[1]) + sq(int64_t(a[2]) - b[2]);
  }
  // ynr[0] 相对 ynr[before]、ynr[after] 的三通道二阶差平方和。
  static inline int64_t curvature(const int3 *ynr, int before, int after)
  {
    int64_t sum = 0;
    for (int c = 0; c < 3; ++c)
      sum += sq(2 * int64_t(ynr[0][c]) - ynr[before][c] - ynr[after][c]);
    return sum;
  }

  // 上游 evaluate_ahd 的 homo 散射；计数只做加法，与散射顺序无关。
  void evaluate_homo(int i)
  {
    int hvdir[4] = {Pw, Pe, Pn, Ps};
    int moff = row_offset(i) + kMargin;
    for (int j = 0; j < iwidth; j++, ++moff)
    {
      int3 *ynr;
      float ydiff[2][4];
      int64_t uvdiff[2][4];
      for (int d = 0; d < 2; ++d)
      {
        ynr = &yuv[d][moff];
        for (int k = 0; k < 4; k++)
        {
          ydiff[d][k] = float(ABS(ynr[0][0] - ynr[hvdir[k]][0]));
          uvdiff[d][k] = uv_distance(ynr[0], ynr[hvdir[k]]);
        }
      }
      float yeps =
          MIN(MAX(ydiff[0][0], ydiff[0][1]), MAX(ydiff[1][2], ydiff[1][3]));
      int64_t uveps =
          MIN(MAX(uvdiff[0][0], uvdiff[0][1]), MAX(uvdiff[1][2], uvdiff[1][3]));
      for (int d = 0; d < 2; d++)
      {
        ynr = &yuv[d][moff];
        for (int k = 0; k < 4; k++)
          if (ydiff[d][k] <= yeps && uvdiff[d][k] <= uveps)
          {
            homo[d][moff + hvdir[k]]++;
            if (k / 2 == d)
            {
              for (int m = 2; m < 4; ++m)
              {
                int hvd = m * hvdir[k];
                if (ABS(ynr[0][0] - ynr[hvd][0]) < yeps &&
                    uv_distance(ynr[0], ynr[hvd]) < uveps)
                {
                  homo[d][moff + hvd]++;
                }
                else
                  break;
              }
            }
          }
      }
    }
  }

  // 上游 evaluate_ahd 的方向判定。
  void evaluate_dirs(int i)
  {
    int moff = row_offset(i) + kMargin;
    for (int j = 0; j < iwidth; j++, ++moff)
    {
      char hm[2];
      for (int d = 0; d < 2; d++)
      {
        hm[d] = 0;
        char *hh = &homo[d][moff];
        for (int hx = -1; hx < 2; hx++)
          for (int hy = -1; hy < 2; hy++)
            hm[d] += hh[nr_offset(hy, hx)];
      }
      char d = 0;
      if (hm[0] != hm[1])
      {
        if (hm[1] > hm[0])
        {
          d = VERSH;
        }
        else
        {
          d = HORSH;
        }
      }
      else
      {
        const int3 *v = &yuv[1][moff];
        const int64_t gv = curvature(v, Pn, Ps) +
                           curvature(v + Pn, Pn, Ps) / 2 +
                           curvature(v + Ps, Pn, Ps) / 2;
        const int3 *h = &yuv[0][moff];
        const int64_t gh = curvature(h, Pw, Pe) +
                           curvature(h + Pw, Pw, Pe) / 2 +
                           curvature(h + Pe, Pw, Pe) / 2;
        if (gv > gh)
          d = HOR;
        else
          d = VER;
      }
      ndir[moff] |= d;
    }
  }

  void refine_ihv_dirs(int i)
  {
    int moff = row_offset(i) + kMargin;
    for (int j = 0; j < iwidth; j++, ++moff)
    {
      if (ndir[moff] & HVSH)
        continue;
      int nv = (ndir[moff + Pn] & VER) + (ndir[moff + Ps] & VER) +
               (ndir[moff + Pw] & VER) + (ndir[moff + Pe] & VER);
      int nh = (ndir[moff + Pn] & HOR) + (ndir[moff + Ps] & HOR) +
               (ndir[moff + Pw] & HOR) + (ndir[moff + Pe] & HOR);
      nv /= VER;
      nh /= HOR;
      if ((ndir[moff] & VER) && nh > 3)
      {
        ndir[moff] &= ~VER;
        ndir[moff] |= HOR;
      }
      if ((ndir[moff] & HOR) && nv > 3)
      {
        ndir[moff] &= ~HOR;
        ndir[moff] |= VER;
      }
    }
  }

  void refine_hv_dirs(int i, int js)
  {
    int moff = row_offset(i) + kMargin + js;
    for (int j = js; j < iwidth; j += 2, moff += 2)
    {
      int nv = (ndir[moff + Pn] & VER) + (ndir[moff + Ps] & VER) +
               (ndir[moff + Pw] & VER) + (ndir[moff + Pe] & VER);
      int nh = (ndir[moff + Pn] & HOR) + (ndir[moff + Ps] & HOR) +
               (ndir[moff + Pw] & HOR) + (ndir[moff + Pe] & HOR);
      bool codir = (ndir[moff] & VER)
                       ? ((ndir[moff + Pn] & VER) || (ndir[moff + Ps] & VER))
                       : ((ndir[moff + Pw] & HOR) || (ndir[moff + Pe] & HOR));
      nv /= VER;
      nh /= HOR;
      if ((ndir[moff] & VER) && (nh > 2 && !codir))
      {
        ndir[moff] &= ~VER;
        ndir[moff] |= HOR;
      }
      if ((ndir[moff] & HOR) && (nv > 2 && !codir))
      {
        ndir[moff] &= ~HOR;
        ndir[moff] |= VER;
      }
    }
  }

  // 只写核心行；HOT 像素读回的仍是本带尚未写回的原始值。
  void combine_line(int i)
  {
    int moff = row_offset(i) + kMargin;
    size_t i_out = size_t(i) * iwidth;
    ushort(*image)[4] = libraw.imgdata.image;
    for (int j = 0; j < iwidth; j++, ++moff, ++i_out)
    {
      if (ndir[moff] & HOT)
      {
        int c = libraw.COLOR(i, j);
        rgb_ahd[1][moff][c] = rgb_ahd[0][moff][c] = image[i_out][c];
      }
      if (ndir[moff] & VER)
      {
        image[i_out][0] = rgb_ahd[1][moff][0];
        image[i_out][3] = image[i_out][1] = rgb_ahd[1][moff][1];
        image[i_out][2] = rgb_ahd[1][moff][2];
      }
      else
      {
        image[i_out][0] = rgb_ahd[0][moff][0];
        image[i_out][3] = image[i_out][1] = rgb_ahd[0][moff][1];
        image[i_out][2] = rgb_ahd[0][moff][2];
      }
    }
  }
};

inline void init_gamma()
{
  // 与上游构造函数相同的表达式；只初始化一次，避免并发解码同时写表。
  static std::once_flag once;
  std::call_once(once, [] {
    float *gammaLUT = AAHD::gammaLUT;
    if (gammaLUT[0] < -0.1f)
    {
      float r;
      for (int i = 0; i < 0x10000; i++)
      {
        r = (float)i / 0x10000;
        gammaLUT[i] =
            0x10000 * (r < 0.0181 ? 4.5f * r : 1.0993f * pow(r, 0.45f) - .0993f);
      }
    }
  });
}

struct WindowPool
{
  std::mutex mutex;
  std::condition_variable available;
  std::vector<Window *> idle;

  Window *acquire()
  {
    std::unique_lock<std::mutex> lock(mutex);
    available.wait(lock, [this] { return !idle.empty(); });
    Window *window = idle.back();
    idle.pop_back();
    return window;
  }
  void release(Window *window)
  {
    {
      std::lock_guard<std::mutex> lock(mutex);
      idle.push_back(window);
    }
    available.notify_one();
  }
};

/*
 * 返回 false 表示不适用（非 Bayer），由上游实现处理。progress(iteration, expected)
 * 只在调用线程、并行区域之外调用；可抛出取消异常。
 */
template <typename Progress> bool interpolate(LibRaw &libraw, Progress &&progress)
{
  const int iwidth = libraw.imgdata.sizes.iwidth;
  const int iheight = libraw.imgdata.sizes.iheight;
  if (libraw.imgdata.idata.filters <= 1000 || iwidth <= 0 || iheight <= 0)
    return false;

  Shared shared;
  shared.libraw = &libraw;
  shared.iwidth = iwidth;
  shared.iheight = iheight;
  shared.nr_width = iwidth + kMargin * 2;
  for (int i = 0; i < 3; ++i)
    for (int j = 0; j < 3; ++j)
    {
      shared.yuv_cam[i][j] = 0;
      for (int k = 0; k < 3; ++k)
        shared.yuv_cam[i][j] +=
            AAHD::yuv_coeff[i][k] * libraw.imgdata.color.rgb_cam[k][j];
    }
  init_gamma();

  const int coreRows = core_rows();
  const int bands = (iheight + coreRows - 1) / coreRows;
  const int workers = MAX(1, rawlab_libraw_effective_max_threads());
  const int concurrent = MIN(workers, bands);
  // 一批最多 2 倍并发条带：光晕快照只随并发数增长，批内仍可动态分配。
  const int batchBands = MIN(bands, concurrent * 2);
  const size_t haloRows = size_t(kHaloAbove + kHaloBelow);

  // 先分配全部临时内存；失败时与上游一样抛出且 image 未被改动。
  std::vector<std::unique_ptr<Window>> windows;
  WindowPool pool;
  windows.reserve(concurrent);
  pool.idle.reserve(concurrent);
  for (int k = 0; k < concurrent; ++k)
  {
    std::unique_ptr<Window> window(new Window(shared.nr_width));
    if (!window->storage)
      throw LIBRAW_EXCEPTION_ALLOC;
    pool.idle.push_back(window.get());
    windows.push_back(std::move(window));
  }
  const auto release = [](void *pointer) { free(pointer); };
  std::unique_ptr<ushort, decltype(release)> halos(
      static_cast<ushort *>(calloc(size_t(batchBands) * haloRows * iwidth +
                                       size_t(kHaloAbove) * iwidth + 1,
                                   sizeof(ushort))),
      release);
  if (!halos)
    throw LIBRAW_EXCEPTION_ALLOC;
  ushort *const carry = halos.get() + size_t(batchBands) * haloRows * iwidth;
  const int statBlocks = (iheight + kCoreRows - 1) / kCoreRows;
  std::vector<int> partial(size_t(statBlocks) * 6);

  ushort(*image)[4] = libraw.imgdata.image;
  const auto colorOf = [&libraw](int row, int col) {
    int c = libraw.COLOR(row, col);
    return c == 3 ? 1 : c;
  };
  const auto compactRows = [&](ushort *out, int first, int count) {
    for (int g = first; g < first + count; ++g)
    {
      int col_cache[48];
      for (int j = 0; j < 48; ++j)
        col_cache[j] = colorOf(g, j);
      const ushort(*row)[4] = image + size_t(g) * iwidth;
      ushort *dst = out + size_t(g - first) * iwidth;
      for (int j = 0; j < iwidth; ++j)
        dst[j] = row[j][col_cache[j % 48]];
    }
  };

  // 整幅图的通道极值：与上游构造函数同口径（初值取 image[0]，跳过零值）。
  rawlab_libraw_parallel_for_each(statBlocks, [&](int band) {
    int *range = &partial[size_t(band) * 6];
    range[0] = range[1] = range[2] = 0;
    range[3] = range[4] = range[5] = 0xffff;
    const int last = MIN(iheight, (band + 1) * kCoreRows);
    for (int i = band * kCoreRows; i < last; ++i)
    {
      int col_cache[48];
      for (int j = 0; j < 48; ++j)
        col_cache[j] = colorOf(i, j);
      for (int j = 0; j < iwidth; ++j)
      {
        int c = col_cache[j % 48];
        unsigned short d = image[size_t(i) * iwidth + j][c];
        if (d != 0)
        {
          range[c] = MAX(range[c], int(d));
          range[3 + c] = MIN(range[3 + c], int(d));
        }
      }
    }
  });
  for (int c = 0; c < 3; ++c)
  {
    int maximum = 0, minimum = image[0][c];
    for (int band = 0; band < statBlocks; ++band)
    {
      maximum = MAX(maximum, partial[size_t(band) * 6 + c]);
      minimum = MIN(minimum, partial[size_t(band) * 6 + 3 + c]);
    }
    shared.channel_maximum[c] = ushort(maximum);
    shared.channel_minimum[c] = ushort(minimum);
  }

  for (int first = 0; first < bands; first += batchBands)
  {
    const int count = MIN(batchBands, bands - first);
    // 回调只在调用线程运行；取消时已完成的批次保留结果，与上游的部分结果语义一致。
    // 与 VNG 补丁相同：iteration 为本批首条带序号（从 1 开始），expected 为条带总数。
    progress(first + 1, bands);
    // 写回前先为批内每条带快照光晕；批首的上方光晕取自上一批写回前的保存行。
    rawlab_libraw_parallel_for_each(count, [&](int k) {
      const int band = first + k;
      const int core0 = band * coreRows;
      const int core1 = MIN(iheight, core0 + coreRows);
      ushort *above = halos.get() + size_t(k) * haloRows * iwidth;
      ushort *below = above + size_t(kHaloAbove) * iwidth;
      const int top = MAX(0, core0 - kHaloAbove);
      if (k == 0 && band > 0)
        memcpy(above, carry + size_t(kHaloAbove - (core0 - top)) * iwidth,
               size_t(core0 - top) * iwidth * sizeof(ushort));
      else
        compactRows(above, top, core0 - top);
      compactRows(below, core1, MIN(iheight, core1 + kHaloBelow) - core1);
    });
    const int next = first + count;
    if (next < bands)
      compactRows(carry, next * coreRows - kHaloAbove, kHaloAbove);
    rawlab_libraw_parallel_for_each(count, [&](int k) {
      const int band = first + k;
      const int core0 = band * coreRows;
      const int core1 = MIN(iheight, core0 + coreRows);
      const ushort *above = halos.get() + size_t(k) * haloRows * iwidth;
      Window *window = pool.acquire();
      Band(shared, *window, core0, core1, above, above + size_t(kHaloAbove) * iwidth).run();
      pool.release(window);
    });
  }
  return true;
}

} // namespace rawlab_aahd

extern "C" DllDef void rawlab_libraw_set_aahd_core_rows(int rows)
{
  // 下限保证光晕不越过相邻一条带；上限已超过 LibRaw 支持的最大高度。
  const int minimum =
      MAX(1, MAX(rawlab_aahd::kHaloAbove, rawlab_aahd::kHaloBelow));
  rawlab_aahd::gCoreRowsOverride.store(
      rows > 0 ? MIN(MAX(rows, minimum), 1 << 16) : 0,
      std::memory_order_release);
}
