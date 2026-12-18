# LPZ 2.0 游戏内菜单

游戏内完整菜单和简易菜单默认使用简体中文。在游戏关闭时编辑 `/data/lpz/config.txt`，写入单独一行 `lang=en`，下次启动时使用原版英文。改为 `lang=zh` 或删除这一行可恢复中文。配置保存时会写回当前语言。语言不参与设置分享码。

按住 L3 + R3 + 方向键右，或使用配置中的菜单快捷键。完整菜单用 L1 / R1 切换标签页。“界面”中的性能显示选项已翻译，游戏画面上的 FPS 卡片、Summary 和 Debug 面板仍使用英文。系统通知、日志及 7979 网页保留原文。

## 绘制路径

- `source/mihawk/menu_zh.h` 存放 388 组中英文字符串。游戏内视图在绘制前查表，未命中时沿用原文。选项比较、开关判断、网页和日志继续读取英文。动态提示单独格式化，避免把 UTF-8 文案写进共享的 64 字节英文缓冲区。
- 完整菜单由 `big_build` 和 `v13_draw` 生成 4K 绘制列表。右侧说明按原来的四个槽位手动分行，保留 `~`、`!` 高亮前缀。布局坐标按 1080p 计算，目标宽度为 500 像素。数值列按完整 UTF-8 字符测宽和绘制，数字沿用 0 的前进宽度。中文模式下超过 196 像素的分享码等改用小号字形，给两侧箭头留出间距。
- `mg_utf8` 解码后，`mg_find` 在排序的码点表中二分查找。图集为单通道 8 位覆盖率，行宽 2048。着色器按整数坐标取单个字节，绘制指令限定字形边界。Inter 原有像素及前进宽度保留，裁掉的透明边距计入字形偏移。性能面板使用的所有字重和字号都保留完整的原始字符集。
- 简易菜单走 `menu_view_tabs` 和 `mt_render`。CPU 继续用 `menu_font.h` 绘制 Inter，用同一份新图集读取中文覆盖率。两种菜单与性能面板沿用原有的显存复用及重新上传机制。旧的 `source/menu/font.bin` 由 `mkfont.ps1` 生成，使用 Consolas 字形，与这两条绘制路径分开。

## 生成图集

仓库已包含生成文件 `source/mihawk/menu_atlas_sc.h`。常规构建不需要下载字体。修改词表后，从仓库根目录运行以下命令。复现环境为 macOS、Python 3.12、Pillow 13.0.0 和 FreeType 2.14.3。

```sh
python3 -m venv /tmp/lpz-menu-font
PY=/tmp/lpz-menu-font/bin/python
"$PY" -m pip install Pillow==13.0.0
curl -fL https://raw.githubusercontent.com/notofonts/noto-cjk/Sans2.004/Sans/OTF/SimplifiedChinese/NotoSansCJKsc-Medium.otf -o /tmp/NotoSansCJKsc-Medium.otf
"$PY" source/menu/mkmenu.py /tmp/NotoSansCJKsc-Medium.otf
```

字体为 Noto Sans CJK SC Medium，版本 Sans2.004，采用 [SIL OFL 1.1](../third_party/NotoSansCJK-LICENSE.txt)。脚本校验 OTF 的 SHA-256 为 `ca094f6b0001fb048ca39ddd797a0cdb0179e1e55c6561e111c49c3e6a61d7b7`。原始 [Inter](../third_party/Inter-LICENSE.txt) 图集 `menu_atlas.h` 只作为生成输入。

译文每项一行。脚本从词表提取 455 个汉字和 10 个标点符号，36 px 字体覆盖全部 465 个码点。分组注释决定额外字号，Small 使用 30 px，Title、Tab、Value 和 ShortLabel 使用 46 px。固定英文标题的拉丁字符集由脚本中的 `CAPTIONS` 指定，增加固定英文文案时同步检查。字形按高度、宽度降序装入首个能容纳它的行。生成器会拒绝缺字、重复键和图集溢出。

## 内存与验证

EX、EX1080 和 EX1440 的图像表均将菜单面板放在图像区偏移 `0x5440000`，总大小 `0x6d0000`。以下偏移相对于面板起点。

| 用途 | 起始偏移 | 容量 |
| --- | --- | --- |
| 字形图集 | `0x000000` | 分配 `0x1d0000`，描述符可读 468,480 个 32 位字 |
| 绘制列表 | `0x1d0000` | 3 × 64 KiB |
| 两张模糊背景图 | `0x200000`、`0x290000` | 每张 `0x90000` |

新图集为 2048 × 878，上传 1,798,144 字节，比原来的 2048 × 915 少 75,776 字节。索引和字形度量占 28,540 字节，翻译表指针占 6,208 字节，字符串保守上限为 18,874 字节。计入语言变量和两个 128 字节缓冲区，合计最多 1,852,026 字节。`menu_gpu.h` 的静态断言检查数据总量、图集描述符、面板边界和词条数。没有新增 GPU 分配，也没有修改 G6 的 76 MiB 尾部或插帧图像布局。

```sh
./build-g6.sh
G6_SUBS_DIR=../gta6-subs-ps5 ../gta6-subs-ps5/server/.venv/bin/python -Bu tests/g6_loopback.py
"$PY" tests/menu_preview.py /tmp/lpz-menu-preview
```

主机测试将配置读写重定向到临时目录，检查默认语言、英文持久化、码点和图集边界、中文文本宽度及 492 个焦点状态的列表容量。预览用实际 C 代码生成绘制指令和短菜单图像，输出中英文各 11 张 PNG。完整菜单以纯色背景模拟游戏背景，图形抗锯齿、HDR 映射和实际 GPU 合成效果仍需真机确认。英文沿用原版排版，极宽的分享码在编辑时可能碰到箭头，可对比 `en-code.png` 和 `zh-code.png`。
