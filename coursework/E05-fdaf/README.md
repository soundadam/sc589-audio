# E05 基于频域自适应滤波的系统辨识

板上产生白噪声，通过一个预设的 FIR“未知系统”，再用频域自适应滤波器（FDAF）从输入和输出估计它的冲激响应。
标准 FDAF 是 256 个抽头（帧移 256，FFT 512）；分区 FDAF 是 1024 个抽头，分 4 区、每区 256，延迟仍是 256 个样本（5.33 ms）。

## 文件

| 文件 | 内容 |
|---|---|
| `design.py` | 两个未知系统（256 与 1024 抽头，噪声乘指数衰减），写出 `dsp/fdaf_coeffs.{c,h}` |
| `fdaf.py` | 按公式写的双精度 FDAF，以及经 ctypes 调用 `dsp/fdaf.c` |
| `live.py` | 板子运行时从串口记下经 DAC、ADC 辨识出的抽头，写成 `build/E05/live.log` |
| `figures.py` | 仿真、作图，把报告引用的数字写成 `build/E05/results.tex`；有 `board.log`、`live.log` 时加上板上的结果 |
| `test_chain.py` | `fdaf.c` 对双精度参考，处理链把输出接回输入后的辨识，`make check` 运行 |
| `report.tex` | 报告正文，ICASSP 双栏版式（`../common/spconf.sty`，中文适配在 `../common/labreport.sty` 的 `conference` 选项） |

C 代码在 `firmware/audio_loopback/`：

| 文件 | 内容 |
|---|---|
| `dsp/fdaf.c` | 标准与分区 FDAF；权值保留在频域、保留在时域、不加约束三种方式 |
| `dsp/noise.h` | 白噪声 |
| `dsp/chain_e05.c` | 实时链：输出 1 是噪声，输出 2 是噪声通过未知系统，输入 1、2 隔直后送分区 FDAF，输出 3 是误差，输出 4 是估计 |
| `dsp/test/test_fdaf.c` | 对时域定义的双精度参考、失配、分块、静音与电平突变 |
| `platform/report_e05.c` | 启动时在内存里比较各种 FDAF 的收敛与周期数；音频运行后每秒报告电平，定期送出抽头 |
| `platform/live_report.c` | 音频运行时不阻塞地发串口 |

## 在板上运行

```bash
make board EXPERIMENT=E05
```

用音频线把 J16 的 OP1 接 J6 的 IP1，OP2 接 IP2，然后：

```bash
uv run --with pyserial coursework/E05-fdaf/live.py
```

输入电平太低（没接线，或插头没插到底）时固件不送抽头，`live.py` 90 秒后报超时；接好时 x、d 的均方约 3e-3。
辨识出的抽头比 h 整体早 1 个采样，是左右声道的帧对齐造成的（见报告 5.4 节），`figures.py` 对齐后再比较。OP2 是经过系统的噪声，接耳机前先把音量调小。

## 生成报告

```bash
make e05
```

产物在 `build/E05/report.pdf`。缺 `board.log` 或 `live.log` 时，报告里对应的一节是待测的占位。

## 要求

- [x] 预设参数构建未知系统，产生白噪声，同步采集 x 与 d
- [x] FDAF 估计冲激响应，帧移 256，FFT 512
- [x] 梯度约束，两种版本：保留频域滤波器、保留时域滤波器
- [x] 进阶：分区 FDAF，1024 抽头分 4 区；与标准 FDAF 比较运算效率和延迟
- [x] 在板上运行数字域的辨识与计时
- [x] 接线后经 DAC、ADC 的实时辨识
