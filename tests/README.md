# tests

本项目用 Qt Test 写单元/界面用例，由 ctest 统一调度。目录即语义：模块决定归谁，层决定怎么跑。

```
tests/
├─ CMakeLists.txt                 # 定义 my_dock_testlib、引入 helper、挂载 auto/ 与 support/
├─ auto/                          # 全部自动用例
│  ├─ CMakeLists.txt              # 挂载各模块目录
│  ├─ <模块>/                     # 模块名与 src/ 顶层同名（小写、无连字符）
│  │  ├─ CMakeLists.txt           # 挂载层目录
│  │  ├─ unit/     tst_*.cpp      # 纯逻辑：QTEST_GUILESS_MAIN，不依赖 QtGui
│  │  ├─ widget/   tst_*.cpp      # 真 QWidget/QGuiApplication，无头平台
│  │  └─ desktop/  tst_*.cpp      # 依赖真实桌面（AppBar 工作区、全局热键、真实窗口）
│  └─ ...
└─ support/                       # 测试支撑库 my_dock_testlib_ui 与共享夹具（fakes/）
```

## 命名

| 对象 | 规则 | 例 |
|---|---|---|
| 模块目录 | 与 `src/` 顶层同名，小写无连字符 | `core/`、`ui/`、`widgets/` |
| 层目录 | 只能是 `unit` / `widget` / `desktop` | `ui/widget/` |
| 用例文件 | `tst_<类名全小写>.cpp` | `tst_dockwindow.cpp` |
| 用例类 | `<类名>Test`，文件末尾 `#include "tst_<名字>.moc"` | `class DockWindowTest` |
| 可执行目标 / ctest 名 | 与文件同名，`tst_<类名全小写>` | `tst_dockwindow` |
| ctest label | 由层目录决定 | `ctest -L widget` |

一个被测类对应一个可执行文件。

## 分层与运行

| 层 | 环境 | 内容 | 命令 |
|---|---|---|---|
| `unit` | 无 QtGui | 纯逻辑，毫秒级 | `ctest --test-dir build/debug -L unit` |
| `widget` | `QT_QPA_PLATFORM=minimal`，`MYDOCK_GUI_TESTS=1`（helper 自动注入） | 真 QWidget / 对话框，不需要显示器 | `ctest --test-dir build/debug -L widget` |
| `desktop` | 真实桌面 | AppBar 工作区、全局热键、dock 主窗口、运行窗口枚举 | `.\scripts\run-gui-tests-sandbox.ps1` |

本仓库的 Qt 只部署 `windows` / `direct2d` / `minimal` 三个平台插件，没有 `offscreen`，因此无头层用 `minimal`。不用 `set_tests_properties` 手工覆盖平台：`LABELS widget` 已经由 helper 处理。

## 新增用例

1. 在 `tests/auto/<模块>/<层>/` 放 `tst_<名字>.cpp`；
2. 在该层的 `CMakeLists.txt` 里注册。

同层用例依赖一致时用目录级注册：

```cmake
mydock_add_tests_in_dir(LIBS my_dock_core LABELS unit)
```

依赖有差异（需要额外源文件、库或资源）时逐条注册：

```cmake
mydock_add_test(
    NAME       sysmonwidget
    SOURCES    tst_sysmonwidget.cpp
    MODULE_SRC ${CMAKE_SOURCE_DIR}/src/widgets/items/SysMonWidget.cpp
    LIBS       my_dock_testlib_ui
               Qt6::Widgets
               Qt6::Gui
    DATA_AS    ${CMAKE_SOURCE_DIR}/assets/icons/app/app-launcher.png
               icons/app/app-launcher.png
    LABELS     widget
    TESTLIB    OFF
)
```

`mydock_add_test()` 的参数（定义在 `cmake/MyDockTest.cmake`）：

| 参数 | 作用 |
|---|---|
| `NAME` | 目标与 ctest 名后缀，最终为 `tst_<NAME>` |
| `SOURCES` | 用例源文件（同目录相对路径） |
| `LIBS` | 额外链接库；通常至少写被测模块库 |
| `MODULE_SRC` | 需要在本目标里单独编译的实现（例如用到 `MYDOCK_TESTING` 门控接口时） |
| `INCLUDES` | 额外 include 目录 |
| `LABELS` | `unit` / `widget` / `desktop`；`widget` 会自动注入无头平台 |
| `ENVIRONMENT` | 追加环境变量（如 `MYDOCK_GUI_TESTS=1`） |
| `DATA` | 测试数据文件，挂到 `:/`（绝对路径自动取 basename 作别名） |
| `DATA_AS` | 「文件, 别名」成对，用于保留 `:/icons/ui/*.svg` 这类目录结构 |
| `APP_ASSETS` | `ON` 时按根 CMakeLists 的 `MYDOCK_APP_ASSETS` 把整棵 `assets/` 挂到 `:/` |
| `TESTLIB` | 默认 `ON` 会额外链 `my_dock_testlib`；已链模块库时写 `OFF`，避免同一实现出现两份 |

## 公共夹具

- `tests/support` 的 `my_dock_testlib_ui` 提供小部件/窗口用例的脚手架（`WidgetContextImpl`、`WidgetFactory`、`WidgetStore`、`WidgetWindow`、皮肤加载）与 `fakes/`，需要测试专用接口，因此公开 `MYDOCK_TESTING`；
- 用例只需声明自身差异（被测部件实现、额外库、测试数据），不要重复列脚手架源文件；
- `my_dock_testlib` 提供 core / dock / launcher 的纯逻辑源码，供没有对应模块库的用例使用。

## 约定

- 路径一律用 `${CMAKE_SOURCE_DIR}` / `${CMAKE_BINARY_DIR}` 绝对拼接；
- 同一份 `.cpp` 不要在一个目标里被编译两次（模块库 + 手工源文件同时出现时，确认它们不是同一实现）；
- 需要测试专用接口时在目标上加 `MYDOCK_TESTING`；生产目标没有该宏，生产代码误用测试接口会直接编译失败；
- **测试入口集中放在 `tests/support/<模块>/<层>/<类名>TestApi.hpp`**（例如
  `tests/support/ui/dock/DockWindowTestApi.hpp`），与 `src/` 路径同构。形态是一个 friend 结构体：
  方法全为 `static`，接收者作第一个参数（观察用 `const&`、驱动用 `&`），名字不带 `ForTesting` 后缀，
  调用形如 `DockWindowTestApi::iconRect(window, 0)`。生产头里只留前置声明与
  `friend struct XxxTestApi;`（在 `MYDOCK_TESTING` 内），不写任何测试逻辑；
- 这类头文件**只能是 header-only**：测试目标用 `MYDOCK_TESTING` 重编 `src/` 实现，再链一个不带
  该宏的静态库会拿到两套类布局（ODR 冲突，启动即崩），所以不要把它们做成静态库；
- 用例用 `QTemporaryDir` 注入路径，不读写真实的 `AppConfigLocation`；
- 拉起外部进程或占用命名管道的用例（例如 `tst_hostsupervisor`）要标 `RUN_SERIAL`，否则 `ctest -j` 并行时会互相干扰。
