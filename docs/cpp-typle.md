# my_dock C++ / Qt 编码规范

> 本文档是 my_dock 仓库的 C++ 编码约定，AI agent 与人类开发者提交代码时**必须**遵循。
> 基础框架参考 [dkbnull/hello-skill · cpp](https://github.com/dkbnull/hello-skill/blob/main/languages/skills/cpp/SKILL.md)，并按本项目「Qt 优先」的约束重写：凡 Qt 有对应能力的地方，一律用 Qt，不用标准库替代。
> 格式化以仓库根目录 [.clang-format](../.clang-format) 为唯一事实来源，本文只解释、不重复其配置值。
> 与 [git-workflow.md](git-workflow.md) 并列：本文管代码，那边管分支与提交。

---

## 一、技术栈约束

| 项 | 约定 |
|---|---|
| 语言标准 | C++17（`CMAKE_CXX_STANDARD 17`，不启用 C++20/23 特性） |
| UI 框架 | Qt 6（`qtbase`，vcpkg 安装），Dock 本体用 **Qt Widgets + QPainter 自绘** |
| 构建 | CMake + `qt_standard_project_setup()` / `qt_add_executable()`，AUTOMOC/AUTORCC/AUTOUIC 全开 |
| 依赖 | 一律通过 vcpkg manifest 引入，禁止手工拷贝 DLL 或 SDK 目录 |
| 警告 | MSVC `/W4 /permissive-`，警告即错误（`/WX`），CI 与本地一致 |
| 静态分析 | clang-tidy（`.clang-tidy`）+ cppcheck，规则集随代码库演进而收紧 |
| 格式化 | `scripts/format.ps1 -Fix`（只处理 C++ 源码），提交前 `scripts/format.ps1` 必须通过 |
| 平台 | Windows 10/11 x64，Per-Monitor DPI V2；平台相关代码限定在 `src/win/` |

> Qt 用动态链接（`x64-windows`），发布形态是**便携目录**（exe + Qt DLL + `windeployqt` 产物），不追求单文件 exe。这是选择 Qt 的既定代价，不要在代码里为「单 exe」做妥协设计。

---

## 二、Qt 优先原则（本文档的核心）

### 2.1 总则

1. **跨模块接口只用 Qt 类型**：函数签名、信号槽、`Q_PROPERTY`、配置结构体中不得出现 `std::string`、`std::vector`、`std::map`。
2. **实现细节可以用标准库**：算法（`<algorithm>`）、数值、`std::optional`、`std::variant`、`std::chrono`、`std::unique_ptr` 这些 Qt 没有等价物的，正常使用。
3. **两者都在时选 Qt**：字符串、容器、文件、正则、时间、线程、锁、原子量、日志、JSON，一律 Qt。
4. **不混搭**：同一个类里不要一半 `QString` 一半 `std::string`；需要转换时在边界一次性转换（`QString::fromStdString` / `toStdString`）。

### 2.2 对照表

| 能力 | 本项目写法 | 禁止 / 说明 |
|---|---|---|
| 字符串 | `QString`、`QStringView`、`QLatin1StringView` | 禁止 `std::string` 出现在接口上 |
| 字节串 | `QByteArray`、`QByteArrayView` | 禁止 `char*` 裸传 |
| 动态数组 | `QList<T>`（Qt 6 即 vector 语义） | 禁止 `std::vector` 出现在接口上 |
| 映射 | `QHash` / `QMap` | 需要有序遍历用 `QMap` |
| 共享指针 | `QSharedPointer<T>` / `QWeakPointer<T>` | 非 QObject 对象用 |
| 独占指针 | `std::unique_ptr<T>` | Qt 无对应，允许 |
| QObject 观察引用 | `QPointer<T>` | 对象销毁后自动置空，跨窗口/跨线程引用必用 |
| 线程 | `QThread`、`QThreadPool` + `QRunnable` | 禁止裸 `std::thread` |
| 异步任务 | `QtConcurrent::run` + `QFuture` / `QFutureWatcher` | 禁止在 GUI 线程同步等待 |
| 互斥锁 | `QMutex` + `QMutexLocker` / `QReadWriteLock` + `QReadLocker` | 禁止手动 `lock()/unlock()` |
| 条件变量 | `QWaitCondition` | — |
| 原子量 | `QAtomicInt`、`QAtomicPointer` | 计数、标志位优先原子量而非锁 |
| 定时器 | `QTimer`、`QElapsedTimer`、`QDeadlineTimer` | 禁止 `Sleep()` / 忙等 |
| 文件与路径 | `QFile`、`QSaveFile`、`QDir`、`QFileInfo`、`QStandardPaths` | 配置落盘必须 `QSaveFile` 原子写 |
| 正则 | `QRegularExpression` | 禁止 `std::regex` |
| JSON | `QJsonDocument` / `QJsonObject` / `QJsonArray` | 配置与 IPC 统一 QJson，禁止 nlohmann-json |
| 日志 | `qCDebug` / `qCInfo` / `qCWarning` + `QLoggingCategory` | 禁止 `printf` / `std::cout` |
| 事件 | `QEvent` 子类 + `event()` / `eventFilter()` | 跨线程用 `QMetaObject::invokeMethod` |
| 属性 | `Q_PROPERTY` + 属性系统 | 动画目标只走属性系统 |
| 函数对象 | `std::function` | 槽优先函数指针 / lambda |

### 2.3 需要显式注册的场景

跨线程信号槽、`QVariant` 存取用到自定义类型时，必须注册元类型：

```cpp
Q_DECLARE_METATYPE(my_dock::DockItem)   // 让 QVariant 与队列连接认识该类型
```

枚举作为信号参数时用 `Q_ENUM` / `Q_ENUM_NS`，不要在槽里传裸 `int`。

### 2.4 基础类型

Qt 已为跨平台定义了整型与浮点别名，项目内**一律使用 Qt 类型**，不直接写 `int` / `long` / `short` / `unsigned` / `size_t` / `double` / `float`。

| 用途 | 使用 | 说明 |
|---|---|---|
| 8 / 16 / 32 / 64 位有符号整数 | `qint8` / `qint16` / `qint32` / `qint64` | 宽度明确，避免 LP64 与 LLP64 差异 |
| 无符号整数 | `quint8` / `quint16` / `quint32` / `quint64` | 同上 |
| 容器下标与元素个数 | `qsizetype` | 与 `QList::size()` / `QString::size()` 返回值一致，64 位平台为 64 位 |
| 指针差值 | `qptrdiff` | — |
| 指针宽度整数 | `qintptr` / `quintptr` | 句柄、哈希值等 |
| 浮点 | `qreal` | 默认即 `double`；确实需要单精度时显式写 `float` 并在注释里说明原因 |
| 兼容别名 | `uchar` / `ushort` / `uint` / `ulong` / `qlonglong` / `qulonglong` | 只在对接平台 API 时使用 |

强制规则：

- 新增变量、成员、参数、返回值不得出现裸 `int`、`long`、`short`、`unsigned`、`size_t`、`double`、`float`。
- 像素坐标与尺寸等交给 `QRect` / `QSize` 的数值用 `qint32`；下标与计数用 `qsizetype`。
- 与 C 标准库、Win32 API 交界处必须显式转换，且转换写在同一行：`static_cast<qint32>(list.size())`。
- 常量同样带类型：`constexpr qint32 kCornerRadius = 18;`、`constexpr qreal kPointSize = 10.0;`。
- 例外：`main(int argc, char* argv[])`、C 库函数签名、模板非类型参数、Qt 自身的虚函数重写签名，按原签名书写。
- 反例：`int count = items.size();` → `const qsizetype count = items.size();`

### 2.5 C++17 特性边界

项目锁定 **C++17**（Qt 6 的最低要求即 C++17），以下 C++20 特性**禁止使用**，评审直接打回：

- Concepts / `requires`
- Ranges（`<ranges>` 与 views）
- `std::span`
- 三路比较 `<=>`
- 指定初始化器 `Foo{.a = 1}`
- `std::jthread` / `std::stop_token`
- `consteval` / `constinit`（`constexpr` 照常可用）
- 模块（`import`）

可以放心使用的 C++17 能力：结构化绑定、`if constexpr`、内联变量、`std::optional`、`std::variant`、`std::string_view`（仅限局部变量与实现细节，跨模块接口仍用 Qt 类型；不链接 Qt 的 `src/installer/` 例外见第四节）、`std::filesystem`（实现细节，接口用 `QDir`/`QFileInfo`）、`[[nodiscard]]`、`[[maybe_unused]]`。

替代写法：`std::span` → `QList<T>` 配合起止下标；`std::jthread` → `QThreadPool` + `QRunnable`；`std::ranges` → `std::for_each` 或显式循环。

---

## 三、命名规范

| 对象 | 规则 | 示例 |
|---|---|---|
| 类 / 结构体 / 枚举类 | PascalCase | `DockWindow`、`IconCache`、`enum class IconClass` |
| 枚举值 | PascalCase | `IconClass::Launchpad` |
| 函数 / 方法 | camelCase（动词开头） | `updateLayout()`、`iconAt(qsizetype index)` |
| 槽 | `on` + 事件名 | `onHoverChanged(qsizetype index)` |
| 信号 | 过去式 / 名词 | `layoutChanged()`、`iconActivated(QString path)` |
| 成员变量 | `m_` + camelCase | `m_hoverIndex`、`m_model` |
| 静态成员 | `s_` + camelCase | `s_instance` |
| 全局常量 | `k` + PascalCase | `kSnapTolerancePx`、`kMaxIconSize` |
| 宏 | `MYDOCK_` 前缀 + UPPER_SNAKE | `MYDOCK_DECLARE_ENUM` |
| 命名空间 | 全小写 | `my_dock::dock` |
| 文件名 | PascalCase，与主类同名 | `DockWindow.hpp` / `DockWindow.cpp` |
| 测试文件 | `tst_` + 被测类名全小写 | `tst_docklayout.cpp` |
| 资源 | 小写 + 连字符 | `:/icons/launchpad.svg` |

- 头文件统一 `.hpp`，实现 `.cpp`，不出现 `.h`。
- 命名语义化：禁止拼音、禁止 `tmp`/`data2`/`flag1` 这类无信息命名。
- 局部变量短生命周期可短名（`i`、`it`），跨越 10 行以上必须写清语义。

---

## 四、目录与文件结构

```
src/
├─ core/        条目模型、能力表、JSON 配置、设置、运行匹配（纯逻辑）
├─ ipc/         进程间通信公共库：帧编解码、协议通道、子进程连接、进程监督、重启策略、
│               会话管道名、共享内存帧缓冲（QtCore + QtNetwork，契约见 docs/ipc.md）
├─ dock/        布局、放大曲线、命中测试、自动隐藏几何（纯逻辑）
├─ launcher/    启动台数据层：索引、过滤、用户条目与落盘、拖放、网格几何（纯 QtCore）
├─ render/      皮肤契约、JSON 校验与加载、当前皮肤、三段式绘制（QtCore + QtGui）
├─ wallpaper/   壁纸：格式解析 format/、来源 source/、视频解码 media/、场景渲染 scene/（含 rhi/）
├─ win/         Win32 封装，按子域分 common/（COM 套间守卫、错误码文本）、
│               shell/（图标、快捷方式、回收站、桌面图标）、
│               audio/（回环采集）、system/（AppBar、壁纸、背景、电源、定位、统计）、
│               input/（全局热键、开始菜单、运行窗口）
├─ widgets/     小部件宿主：host/（业务协议、宿主连接与监督、窗口基类、上下文、持久化）、items/（内置小部件）
├─ installer/   MSI 卸载自定义动作 DLL（不链接 Qt，见本节末尾的例外）
├─ widgethost/  宿主进程入口
├─ ui/          界面层，按子域分 dock/、launchpad/、dialogs/、common/
└─ main.cpp     入口与单实例
tests/          Qt Test 用例：tests/auto/<模块>/<层>/tst_*.cpp + tests/support/（测试支撑库与夹具）
assets/         图标与内置皮肤（随 qrc 编译）
```

- 头文件与源文件同目录同级放置，不设 `include/` 镜像树。
- 一个类一个文件对（`.hpp` + `.cpp`）；按职责抽协作类，不按编译单元切同一个类。
  判据是职责边界与公开面，不设文件行数阈值——成熟 Qt 项目的主窗口实现普遍在 2000–4500 行，
  它们靠缩小公开面、把功能外移，而不是把窗口类压成几百行。
- 窗口类（`QWidget` / `QDialog` 子类）额外允许两件事：实现可按职责分成 `XxxEvents.cpp` /
  `XxxGeometry.cpp` 等（每片文件头写明边界，虚函数覆盖留在主文件）；成员与只服务实现的依赖头
  收进同名内部头 `Xxx_p.hpp` 的 `class Xxx::Private`，公开头只留窗口语义、公开入口与常量。
  参考 `src/ui/dock/DockWindow.hpp` 与 `DockWindow_p.hpp`。
- 新增协作类先把**接口**设计窄：接口与实现等宽的浅模块不值得抽，直接留在原处并说明理由。
- `core/` / `dock/` / `render/` / `launcher/` 不得包含 `QWidget` 派生头文件；依赖方向由 CMake 目标链接关系强制（`target_link_libraries`），反向 include 会编译失败。
- **例外：`src/installer/` 不链接 Qt。** 它编进 MSI 的卸载自定义动作 DLL，运行在 msiexec 的
  进程里（此时安装目录中的 Qt DLL 可能已被删除），只能用 Win32 API 与 `msi.lib`，CRT 静态链接。
  因此该目录的接口用 `std::wstring` / `std::wstring_view` 与 `bool`，也不受 §2.5「`std::string_view`
  仅限局部变量与实现细节」的限制；其余模块仍按 Qt 优先处理。

---

## 五、头文件规范

```cpp
#pragma once

// 1. Qt 头文件（按类包含，禁止 <QtWidgets> 整体包含）
#include <QList>
#include <QWidget>

// 2. 第三方 / 系统头文件
#include <windows.h>

// 3. 项目内头文件（引号形式，按字母序排在本组末尾）
#include "core/DockItem.hpp"
#include "render/Skin.hpp"
```

- 只用 `#pragma once`，不用传统 include guard。
- 包含顺序由 [.clang-format](../.clang-format) 的 `IncludeCategories` 决定：C 头 → C++ 标准库 → 尖括号第三方 → 引号项目头。**对应的 .cpp 主头文件不特殊提前**（`IncludeIsMainRegex: '^$'` 已禁止），不要手工打破分组。
- 前置声明优先：仅指针/引用参数时前置声明，不 include。
- 禁止在头文件中 `using namespace`；禁止在头文件中定义非 inline 的非模板函数。
- `Q_OBJECT` 必须是类体第一行（注释之后），否则 moc 不生成元对象。
- 成员排列顺序：类型与枚举 → 静态常量 → 成员变量 → 构造/析构 → public → protected → private。

---

## 六、内存与对象生命周期（Qt 版）

- **QObject 用父子树管理**：`new QWidget(parent)`、`new QAction(this)`；父对象析构即释放，不写 `delete`。
- **禁止 `delete` QObject**：需要延迟销毁用 `deleteLater()`，尤其在槽函数、事件处理内。
- **跨对象观察用 `QPointer`**：持有别人窗口/模型时一律 `QPointer<T>`，不要裸指针 + 手动置空。
- **非 QObject 共享对象用 `QSharedPointer`**，循环引用用 `QWeakPointer` 打断；独占场景用 `std::unique_ptr`。
- 禁止裸 `new`/`delete` 交给调用方管理；禁止 `malloc`/`free`。
- 单例用 `Q_GLOBAL_STATIC`，不要手写懒汉双检锁。
- 禁止拷贝的 QObject 子类显式 `Q_DISABLE_COPY(ClassName)`。
- 跨线程传递对象必须明确所有权：线程池任务里不要持有窗口裸指针，用 `QPointer` + 切回主线程再操作。

---

## 七、字符串、编码与国际化

- 源文件统一 **UTF-8 无 BOM**，编译加 `/utf-8`；禁止 GBK 混入。
- 常量字符串用 `QStringLiteral("...")`，避免每次构造。
- 只读参数用 `QStringView` / `QLatin1StringView`，不传 `const QString&` 造成隐式构造。
- 拼接与格式化用 `QString::arg()` 或 `QStringBuilder`，禁止 `sprintf`。
- **用户可见文本必须包 `tr()`**：`tr("启动台")`，源串用中文便于审阅；`.ts` 翻译为可选增量。
- 路径显示用 `QDir::toNativeSeparators()`；持久化用 `QDir` 规范化结果。

---

## 八、并发与异步

- **GUI 线程不做阻塞工作**：图标解码、目录扫描、Shell 查询全部进 `QThreadPool`。
- 任务用 `QRunnable` + `QThreadPool::globalInstance()`，或 `QtConcurrent::run` 返回 `QFuture`，用 `QFutureWatcher` 回主线程。
- 共享状态用 `QMutex` + `QMutexLocker`；读多写少用 `QReadWriteLock`。
- 跨线程通信只走**信号槽（`Qt::QueuedConnection`）**或 `QMetaObject::invokeMethod(..., Qt::QueuedConnection)`，禁止直接调用对象方法。
- `QTimer` 有线程亲和性：只能在所属线程创建与 start；跨线程用 `QMetaObject::invokeMethod` 切回。
- 禁止忙等、禁止 `Sleep()` 轮询；需要等待用 `QWaitCondition` 或事件驱动。
- 原子标志与计数用 `QAtomicInt`，不要为计数器引入互斥锁。
- 每个后台任务必须可取消（`QAtomicInt` 取消标志），窗口关闭时等待线程池收敛。

---

## 九、信号与槽

- 只用**函数指针语法**（编译期检查）：

```cpp
connect(m_button, &QPushButton::clicked, this, &DockWindow::onLaunchClicked);
```

- 禁止 `SIGNAL()/SLOT()` 字符串宏。
- 第三参数为 `this` 时销毁自动断开；连接生命周期更长的对象时必须显式持有 `QMetaObject::Connection` 并在必要时 `disconnect`。
- 避免在槽里做重活；重活转后台任务，结果用信号回传。
- 防止信号风暴：批量变更时用 `QSignalBlocker`，或在模型层合并通知。
- 信号参数用 Qt 类型；自定义类型先 `Q_DECLARE_METATYPE`。

---

## 十、错误处理

- **业务代码不抛异常**：Qt 事件循环中逃逸的异常会直接 `std::terminate`。
- 可预期失败用返回值表达：`std::optional<T>`、错误码 `enum class ErrorCode`，或项目轻量的 `Result<T>`。
- 构造函数不做可能失败的重活；初始化失败用 `bool init(QString *error)` 两段式（Qt 惯用法），调用处必须检查返回值。
- 槽函数入口如调用可能抛异常的外部库，必须 `try/catch` 并在边界转成日志 + 错误码。
- 错误必须记录：`qCWarning(category) << "..."`，禁止吞掉错误。

---

## 十一、日志

```cpp
Q_LOGGING_CATEGORY(lcDock, "mydock.dock")
```

- 每个模块一个 category，命名 `mydock.<module>`。
- 级别：`qCDebug` 开发细节、`qCInfo` 生命周期节点、`qCWarning` 可恢复异常、`qCCritical` 不可恢复。
- 禁止 `printf` / `std::cout` / `OutputDebugString`。
- 日志不得输出用户隐私路径的完整内容（必要时只打印文件名或哈希）。
- 高频路径（每帧绘制）禁止打印日志。

---

## 十二、格式规范

- **格式化唯一依据是 [.clang-format](../.clang-format)**：Google 基础 + Allman 大括号、4 空格、100 列、指针左贴（`QWidget* parent`）、case 标签缩进。
- 禁止手工对齐、禁止 Tab、禁止提交带格式 diff 的代码。
- 函数体 ≤ 80 行，圈复杂度 ≤ 15，参数 ≤ 5 个（超过用结构体聚合）。
- 控制语句必须带大括号，即使只有一行。
- 空格与换行交给工具，不要手工调整。

---

## 十三、注释规范（强制）

### 13.1 三条硬性要求

1. **每个 `.cpp` / `.hpp` 开头必须有文件级 Doxygen 块**：说明文件作用，并写明注意事项（没有可不写）。
2. **每个函数必须有 Doxygen 注释**：包含作用、参数、返回值；有副作用、线程约束、调用顺序要求的必须写 `@note` / `@warning`。
3. **注释一律中文**：关键代码块前、头文件中的成员变量与宏、平台相关分支、魔数来源都要有注释。禁止英文注释（专有名词、API 名除外）。

### 13.2 文件头模板

```cpp
/**
 * @file   DockWindow.cpp
 * @brief  Dock 主窗口：图标绘制、命中测试与鼠标交互入口。
 *
 * @details
 * 把 DockModel 的图标序列投影为可绘制的布局，并在 paintEvent 中一次性完成
 * 背景、图标、放大效果与提示文本的绘制，避免额外的合成节点开销。
 *
 * @note
 * - 窗口带 Qt::WA_TranslucentBackground 与 Qt::FramelessWindowHint，
 *   改动窗口标志会破坏透明与置顶，必须同步修改覆盖层测试。
 * - 所有像素尺寸都要经 dpiScale() 换算，禁止写死。
 *
 * @warning 不要在 paintEvent 内创建 QPixmap 或查询主题色，否则每帧触发重绘。
 */
```

要点：`@file` 写文件名；`@brief` 一句话；`@details` 说清职责边界；`@note` 写使用约束；`@warning` 写会踩坑的地方。没有注意事项就省略 `@note` / `@warning`，不要留空占位。

### 13.3 函数注释模板

```cpp
/**
 * @brief  根据光标横坐标计算每个图标的放大倍率。
 * @param  cursorX 光标在 dock 坐标系中的 x 坐标，单位像素。
 * @return 与图标数量等长的倍率列表；光标不落在 dock 内时全为 1.0。
 * @note   权重曲线来自皮肤配置 magnifyWeight，缺省为余弦插值。
 * @warning 该函数在 paintEvent 中每帧调用，内部禁止分配堆内存。
 */
QList<qreal> magnifyFactors(qint32 cursorX) const;
```

- 简单 getter/setter 可用单行：`qsizetype hoverIndex() const;  ///< 当前悬停图标下标，-1 表示无。`
- 重载函数、模板函数、运算符重载同样适用。
- 参数含义不能复述类型名（`@param index 下标` 合格，`@param index 类型名` 不合格）。
- 修改函数行为时必须同步注释，过期注释按缺陷处理。

### 13.4 成员、宏与关键代码块

```cpp
private:
    QPointer<DockModel> m_model;   ///< 图标数据源；弱引用，避免与 model 形成环
    QThreadPool m_iconPool;        ///< 图标解码线程池，禁止在 GUI 线程解码
    qsizetype m_hoverIndex{-1};     ///< 当前悬停图标下标，-1 表示无悬停
```

```cpp
/// 边缘吸附容差（像素）：光标距边缘小于该值时判定为吸附。
constexpr qint32 kSnapTolerancePx = 8;

/**
 * @brief 声明一个可被元对象系统识别的枚举。
 * @note  枚举值必须显式赋值，序列化依赖数值稳定，禁止插入中间值。
 */
#define MYDOCK_DECLARE_ENUM(NAME) ...
```

关键代码块（算法、状态机、互斥区、平台分支）前用**块注释**说明意图，而不是逐行复述代码：

```cpp
// 放大权重：以光标为中心做余弦衰减，两端截断为 1.0，保证总宽度不抖。
for (qsizetype i = 0; i < count; ++i) {
    ...
}
```

### 13.5 禁止的注释

- 复述代码的废话：`// i 自增`
- 注释掉的代码：直接删除，Git 负责历史。
- 过期注释、与实现矛盾的注释。
- 非项目路径引用（例如指向本机临时脚本的 `data/xxx.py`）。
- 待办必须带负责人：`// TODO(作者): 补充多屏 DPI 变更的单测`

---

## 十四、代码质量强制要求

- 指针使用前判空；能用引用就不用指针。
- 禁止魔法值：尺寸、颜色、超时、阈值一律 `constexpr` 或配置项。
- 基础类型一律使用 Qt 别名（`qint32` / `qsizetype` / `qreal`），禁止裸 `int` / `size_t` / `double`，见 2.4。
- 容器判空用 `isEmpty()`（Qt），不用 `size() == 0`。
- 禁止 C 风格数组与 `char*` 字符串，用 `QList`、`QByteArray`、`QString`。
- 禁止 `malloc`/`free`；禁止裸 `new`/`delete`（QObject 走父子树）。
- `const` 正确性：不修改的成员函数必须 `const`；不修改的参数必须 `const` 引用或值传递。
- 重写虚函数必须写 `override`；不允许被继承的类写 `final`。
- 枚举一律 `enum class`，禁止裸枚举污染命名空间。
- 优先范围 for；`QList`/`QHash` 遍历用 `std::as_const` 防隐式分离。
- 头文件不整体包含 `<QtWidgets>`、`<QtCore>` 这类聚合头，按类包含。
- 模块分层：`core` 不依赖 `QWidget`；`win` 的 HWND 不外泄到 `ui` 以外。

---

## 十五、测试规范

- 测试框架用 **Qt Test**（`Qt6::Test`），`QSignalSpy` 验证信号。
- 测试文件命名 `tst_<被测类名全小写>.cpp`，放在 `tests/auto/<模块>/<层>/`，用例命名 `void 行为_条件_预期()`。
- 纯逻辑（布局计算、放大曲线、配置解析）必须有单测；窗口与对话框行为用 `widget` 层用例（无头平台）覆盖，真实桌面依赖用 `desktop` 层（沙盒）。
- 没有强制覆盖率门禁：门禁是 `ctest` 全绿（unit / widget 在宿主跑，desktop 在沙盒跑）。
- CTest 统一注册，`ctest --output-on-failure` 作为提交门禁。

---

## 十六、提交前检查清单

```powershell
# 1. 格式（只处理 git 中的 *.cpp / *.hpp / *.h；有差异退出码 1，-Fix 就地修正）
#    不要直接对 Markdown / JSON / PowerShell 运行 clang-format，会被按 C++ 重排
.\scripts\format.ps1

# 2. 静态分析（脚本负责把 MSVC 参数转换为 clang 形式）
.\scripts\clang-tidy.ps1

# 3. 构建（零警告）
.\scripts\build.ps1

# 4. 测试
.\scripts\build.ps1 -Test
```

- [ ] 每个新增/修改的 `.cpp`/`.hpp` 有文件头 Doxygen 块
- [ ] 每个新增/修改的函数有 Doxygen 注释，参数与返回值齐全
- [ ] 新成员变量、宏、关键分支有中文注释
- [ ] 跨模块接口无 `std::string` / `std::vector`
- [ ] 无裸 `new`/`delete`、无 `printf`、头文件无 `using namespace`
- [ ] 无阻塞 GUI 线程的同步等待
- [ ] 无网络调用（离线性要求）

---

## 十七、参考

- [.clang-format](../.clang-format)：格式化唯一依据
- [.clang-tidy](../.clang-tidy)：静态分析规则（当前仅作清单记录，见文件头说明）
- [hello-skill · C++ SKILL](https://github.com/dkbnull/hello-skill/blob/main/languages/skills/cpp/SKILL.md)：本文的基础框架
- [Qt 编码约定](https://wiki.qt.io/Qt_Coding_Style)：命名与信号槽的官方依据

