# E06 基于加权预测误差的混响消除

在 SC589 的音频回环里实时运行 WPE（weighted prediction error）去混响。48 kHz 降到 16 kHz，
512 点 STFT、帧移 256，每个频点用两个声道过去的帧预测晚期混响并减掉，滤波器用加权 RLS 逐帧更新，再升回 48 kHz。

输出 0、1 是去混响后的输入 0、1；输出 2、3 是同样延迟、未处理的输入 0、1，用来对比。输入 2、3 不用。

课件建议用 Matlab 仿真、用 Adobe Audition 生成混响声。本机没有装 Matlab，仿真用 Python（NumPy）写；
混响声用镜像法算出的房间冲激响应卷积干净语音得到，这样早期部分已知，可以算出指标。

## 文件

| 文件 | 内容 |
|---|---|
| `design.py` | 帧长、延迟、抽头数、遗忘因子等参数和分析窗，写出 `dsp/wpe_tables.{c,h}` |
| `wpesim.py` | 双精度仿真：批处理迭代 WPE（Nakatani 等 2010）和固件所用的在线 RLS-WPE |
| `room.py` | 镜像法房间冲激响应；干净语音由 macOS 的 `say` 读出，缓存在 `build/E06/`（不提交）；没有 `say` 时用合成的类语音信号 |
| `metrics.py` | 早期与其余能量比、倒谱距离、频率加权分段信噪比 |
| `figures.py` | 仿真、作图，用 `dsplab.cdsp` 跑固件的 C，把报告引用的数字写成 `build/E06/results.tex`；有 `build/E06/board.log` 时加上板上的结果 |
| `test_chain.py` | C 处理链对 `wpesim.recursive` 的逐样本比较，`make check` 运行 |
| `report.tex` | 报告正文，ICASSP 双栏版式（`../common/spconf.sty`，中文适配在 `../common/labreport.sty` 的 `conference` 选项） |

C 代码在 `firmware/audio_loopback/`：

| 文件 | 内容 |
|---|---|
| `dsp/wpe.c` | STFT、逐频点的加权 RLS、把一帧的运算摊到整个帧移里；1 或多个声道 |
| `dsp/chain_e06.c` | E06 的处理链，以及大数组在 SHARC 内存块里的位置 |
| `dsp/test/test_wpe.c` | 单频点递推对双精度参考、P 的正定性、静音、重构、分块不变 |
| `platform/report_e06.c` | 板上启动时跑一段确定的混响噪声，打印输入输出电平、一段输出和周期数 |

## 迭代

| 回路 | 命令 | 看什么 |
|---|---|---|
| 仿真 | `uv run coursework/E06-wpe/figures.py` | 指标与图，约 1 分钟 |
| C 实现 | `make check` | `test_wpe` 与 `test_chain.py` |
| 听 | `uv run python -m dsplab.wavrun build/E06/reverb_2ch_48k.wav build/E06/out.wav --experiment 6 --play` | 去混响的效果，不经板卡 |
| 板卡 | `make board EXPERIMENT=E06` | 与 Mac 上同一份 C 的差、周期数 |

改参数：改 `design.py`，运行它，再 `make check`。抽头数受内存限制，见报告的“实时实现”一节。

## 在板上听

`figures.py` 会写出 `build/E06/reverb_2ch_48k.wav`：两个麦克风位置的混响语音。把计算机的立体声输出接到输入 0、1
（J6 的 IP1、IP2），播放它，比较输出 0/1（J16 的 OP1、OP2）与 2/3（OP3、OP4）。左右声道要都接：两路信号相同时（单声道），效果明显变差。滤波器需要一两秒收敛。

## 生成报告

```bash
make e06
```

产物在 `build/E06/report.pdf`，署名的规则与 E01 相同。没有 `build/E06/board.log` 时，报告的“板上运行”一节是待测的占位。

## 要求

课程给出的要求：

- [x] 理解 WPE 的原理并仿真验证（用 Python 代替 Matlab）
- [x] 用软件生成混响信号（镜像法，代替 Adobe Audition）
- [x] WPE 的实时 C 实现
- [x] 由计算机播放混响声，经 DSP 实时处理得到去混响信号

实现与验证：

- [x] 纯 C99 的 WPE 进 `dsp/`，`make check` 对双精度参考逐样本比较
- [x] 报告程序在 Mac 上用桩头文件编译运行过，输出与 `figures.py` 的预期一致
- [x] 在 noah 上用 cc21k 编译、链接通过，内存放得下
- [x] 在板上运行：输出与 Mac 最多差 1.2e-7，最忙的一块占预算 43%
- [ ] 在板上听：四路输出都有声音，去混响与未处理的差别待听辨
