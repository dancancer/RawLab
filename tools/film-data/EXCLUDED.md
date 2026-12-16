# 排除清单

下列来源不作为 `data/` 的出处。理由详见 [胶片模拟数据来源与许可调研](../../docs/architecture/film-simulation-data-survey-2026-12-16.md) 第 1 节第 7 点和第 6 节。`tests/test_provenance.py` 自动检查前三类不会出现在来源清单和数据文件里。

| 来源 | 处理 | 原因 |
| --- | --- | --- |
| spectral_film_lut、alcedo-film-lab、fotufilm-engine 里从手册数字化的数值 | 只在 `crosscheck` 里于本机读取比对，报告留在 `.cache/tmp/` | 取用原则是用源头数据、自己数字化；上游数值许可证再宽松也不直接引用 |
| spektrafilm（原名 agx-emulsion）的代码、配置和 LUT | 不读、不用，也不作核对对象 | 尊重作者的额外请求；RawLab 做新工作不以它的代码为参考 |
| fispec | 不作出处，原始资源不随仓库发布；在本机可作为 A5、A2 等环节标定与验算的依据和参考，比对与参考记录不进公开仓库（见 [O1 计划](../../docs/design/film-data/2026-12-16-o1-engine-merge.md) 1.11 节） | 资源不能随包分发 |
| SMPTE ST 2065-2 的 APD 光谱响应、ST 2065-3 的 ADX 编码 | 不用 | SMPTE 保留全部权利，不能随包分发 |
| PyMuPDF | 不用，PDF 解析用 pdfminer.six | AGPL 许可证 |
| python-colormath 的 Status A、Status M 表 | 不用；采用 luce-develop 的转录（`sources.json` 里登记为 `secondary`，带批准记录） | 和 IT2.18-1996 扫描件核对时发现一处抄错（Status A 蓝 480 nm），而且只保留两位小数 |

## 被替代的手册版本

| 手册 | 旧版本 | 处理 |
| --- | --- | --- |
| Kodak E-4050 PORTRA 400 | Revised 2-16，`business.kodakmoments.com/.../e4050_portra_400.pdf`（alcedo-film-lab 用的版本） | 改用 kodakprofessional.com 上的 Revised 1-25；两版的曲线在核对中相差不超过 0.004 |
