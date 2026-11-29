# 第三方素材与许可清单

本文件登记 my_dock 使用的**非自绘**素材（图标、字体、示例数据）及其许可来源。
代码依赖（如 Qt）由 `vcpkg.json` 与各发行包的 `LICENSES/` 承担，不在此重复。

> 图标与皮肤**全部为项目自有素材**：`assets/icons/app/*.png` 由本机 ComfyUI（Qwen-Image 2512）生成共享玻璃砖母版并与自绘字形合成；`assets/icons/ui/*.svg` 与 `assets/icons/glyph/*.svg` 为自绘线性图标；`assets/skins/**` 由 `scripts/make-skins.ps1` 生成。以上均随仓库以 MIT 分发。
>
> 历史上的 Tabler Icons 片段已在 2026-11-29 的图标重制中全部替换并删除，`assets/icons/tabler/` 及其许可文件不再存在。

## 登记规则

1. 新增素材必须同时提交 `assets/icons/<source>/LICENSE-<source>.txt` 原文。
2. 只接受 **MIT / Apache-2.0 / BSD / CC0 / OFL** 等允许再分发的许可。
3. **禁止**引入 GPL / AGPL 项目的素材（如 HaloBar），只允许阅读其交互实现。
4. **禁止**使用任何第三方 Dock 的图标、皮肤或其解包内容。
5. 每份文件记录：来源仓库 URL、原始路径、许可、SHA256、重采样说明。

## 素材登记表

当前**没有第三方图标素材**。新的图标由 `assets/icons/glyph/` 与 `assets/icons/ui/` 中的自绘 SVG 合成，
生成参数与风格规则见 `.agents/design/2026-11-29-icon-and-window-style-v1.md`（本地工作区，不入库）。
## 数据服务与署名要求（天气）

天气小部件（`src/widgets/`，契约见 [docs/widget-host.md](docs/widget-host.md) §8）使用外部
数据服务。这些服务**不随仓库分发任何文件**，但许可条款要求在使用处署名，因此在此登记，
并由界面实现（`WeatherWidget` 底部署名、点击开浏览器）保证满足。

### Open-Meteo — CC BY 4.0

- 来源：[Open-Meteo](https://open-meteo.com/)，预报与地理编码 API，免费层无需 API key。
- 许可：数据按 [CC BY 4.0](https://creativecommons.org/licenses/by/4.0/) 授权，需署名。
- 界面上必须显示的数据署名（原文）：**Weather data by Open-Meteo.com**，且要能点开官网。
  代码里的唯一来源是 `widgets::weatherAttributionText()` / `weatherAttributionUrl()`
  （`src/widgets/WidgetTypes.hpp`）。
- 用量约束：免费层仅限非商业使用，10 000 次/天、5 000 次/小时、600 次/分钟。
  默认 30 分钟刷新、定位结果缓存 24 小时，远低于上限。

### GeoNames — CC BY 4.0

- 来源：[GeoNames](https://www.geonames.org/)，用于地名数据。
- 许可：数据按 CC BY 4.0 授权，需署名。
- 说明：地名数据由 Open-Meteo 的地理编码接口返回，本仓库不存储 GeoNames 数据副本；
  若将来在本地内置地名库，必须在界面上补充 GeoNames 署名并在此登记数据来源与生成方式。

## 数据表登记表

以下数据表由外部数据集**离线生成**后写成 C++ 源码，构建流程不下载任何东西。

### Unicode Character Database (Unihan) — Unicode License v3

- 来源：[Unicode Character Database](https://www.unicode.org/ucd/)，
  数据文件 `https://www.unicode.org/Public/UCD/latest/ucd/Unihan.zip`（UUID 字段 `kMandarin`）。
- 许可：Unicode License v3，Copyright © 1991-2026 Unicode, Inc.
  原文：[`src/launcher/LICENSE-unihan.txt`](src/launcher/LICENSE-unihan.txt)（SHA256：`e7a93b009565cfce55919a381437ac4db883e9da2126fa28b91d12732bc53d96`）。
- 派生方式：取 GB2312 全部汉字（一级 3755 + 二级 3008，共 6763 字）的码位，
  与 `Unihan_Readings.txt` 的 `kMandarin` 主读音求交，去掉声调后**只保留拼音首字母**，
  按码位升序写成 `src/launcher/PinyinTableData.inc`。这是对原始数据的转换
  （转换后不含任何 Unihan 原文）。
- 生成与校验：`scripts/gen-pinyin-table.ps1` 生成该文件，`-Check` 只比对「码位 + 首字母」
  序列（不比对排版）；`.github/workflows/pinyin-table.yml` 在数据或脚本变动时跑这个校验。
- 用途：启动台搜索的拼音首字母匹配（如「微信」→ `wx`）。
- 说明：`PinyinTableData.inc` 的内容由数据表推导，重新生成时会变化，因此不登记其自身
  SHA256；需要复现时按上面的脚本重新生成。

