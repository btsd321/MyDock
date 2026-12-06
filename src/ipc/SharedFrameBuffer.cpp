/**
 * @file   SharedFrameBuffer.cpp
 * @brief  共享内存帧缓冲的 Win32 实现：命名文件映射、头部校验与三缓冲发布 / 读取。
 *
 * @details
 * - 读者（dock）用 CreateFileMappingW
 * 创建映射：安全描述符只允许当前用户，并拒绝接管已存在的同名对象；
 * - 写者（辅助进程）按名字打开映射，只映射「期望尺寸」对应的字节数（节区更小则映射失败），
 *   再逐项校验头部；
 * - 头部字段一律先整体拷贝成本地快照再比对，不在共享内存上反复读取；
 * - 发布与读取严格按 SharedFrameLayout.hpp 的三缓冲协议：写者避开已发布槽与读者持有槽，
 *   读者先登记 readerSlot 再复核 published，复核通过后才拷贝像素。
 *
 * @note
 * - 像素区对读者是不可信数据，但只会被当作像素逐行拷贝，不会被解释；
 * - 帧尺寸上限取 `kSharedFrameMaxPixels`，不依赖任何业务头；它必须与壁纸业务的
 *   `kMaxBackdropFramePixels` 相等，相等性由 `tests/auto/ipc/unit/tst_sharedframebuffer.cpp`
 *   的 static_assert 保证。
 */
#include <QDebug>
#include <QImage>
#include <QLoggingCategory>
#include <QtGlobal>
#include <cstddef>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include "ipc/FrameBufferPool.hpp"
#include "ipc/SharedFrameBuffer.hpp"
#include "ipc/SharedFrameLayout.hpp"

// clang-format off
// windows.h 必须先于 sddl.h，且不能被 clang-format 重排
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <sddl.h>
// clang-format on

namespace my_dock::ipc
{
namespace
{
Q_STATIC_LOGGING_CATEGORY(lcSharedFrame, "mydock.wallpaper.sharedframe")

/// 读取一帧时最多重试的次数：写者连续换槽超过这个次数就放弃本轮，等下一次轮询。
constexpr qint32 kMaxReadAttempts = 3;

/**
 * @brief 头部非原子字段的本地快照（与 `SharedFrameHeader` 前 40 字节同布局）。
 */
struct HeaderSnapshot
{
    quint32 magic;
    quint32 version;
    quint32 generation;
    quint32 pixelFormat;
    quint32 width;
    quint32 height;
    quint32 stride;
    quint32 flags;
    quint64 slotBytes;
};

static_assert(offsetof(SharedFrameHeader, slotBytes) + sizeof(quint64) == sizeof(HeaderSnapshot),
              "HeaderSnapshot 必须与 SharedFrameHeader 的非原子前缀同布局");

/**
 * @brief 写失败原因。
 * @param error 输出位置，可为 nullptr。
 * @param message 原因文本。
 */
void setError(QString* error, const QString& message)
{
    if (error != nullptr)
    {
        *error = message;
    }
}

/**
 * @brief 拼出带 Win32 错误码的说明。
 * @param what 失败的动作。
 * @param code `GetLastError()` 的值。
 * @return 形如「动作（Win32 错误 5）」的文本。
 */
QString win32ErrorText(const QString& what, DWORD code)
{
    return QStringLiteral("%1（Win32 错误 %2）").arg(what).arg(static_cast<qulonglong>(code));
}

/**
 * @brief 判断帧尺寸是否在允许范围内。
 * @param size 帧像素尺寸。
 * @return 宽高为正且总像素不超过上限返回 true。
 */
bool isFrameSizeAllowed(const QSize& size)
{
    return size.width() > 0 && size.height() > 0 &&
           qint64{size.width()} * qint64{size.height()} <= kSharedFrameMaxPixels;
}

/**
 * @brief 一块已映射的文件映射：句柄 + 视图，析构时按序释放。
 */
struct MappedRegion
{
    HANDLE handle{nullptr};  ///< 文件映射句柄
    void* view{nullptr};     ///< 映射视图起点

    MappedRegion() = default;
    MappedRegion(const MappedRegion&) = delete;
    MappedRegion& operator=(const MappedRegion&) = delete;

    /// @brief 释放视图与句柄。
    ~MappedRegion()
    {
        if (view != nullptr)
        {
            ::UnmapViewOfFile(view);
        }
        if (handle != nullptr)
        {
            ::CloseHandle(handle);
        }
    }
};

/**
 * @brief 把映射头部拷成本地快照。
 * @param view 映射视图起点（至少 `kSharedFrameHeaderBytes` 字节）。
 * @return 头部非原子字段的快照。
 */
HeaderSnapshot readSnapshot(const void* view)
{
    HeaderSnapshot snapshot{};
    std::memcpy(&snapshot, view, sizeof(snapshot));
    return snapshot;
}

/**
 * @brief 校验头部快照与本端期望是否逐项一致。
 * @param snapshot 头部快照。
 * @param size 期望帧尺寸。
 * @param generation 期望代号。
 * @param error 不一致时写入原因，可为 nullptr。
 * @return 全部一致返回 true。
 */
bool snapshotMatches(const HeaderSnapshot& snapshot, const QSize& size, quint32 generation,
                     QString* error)
{
    const auto width = static_cast<quint32>(size.width());
    const auto height = static_cast<quint32>(size.height());
    const quint64 stride = quint64{width} * kSharedFrameBytesPerPixel;
    if (snapshot.magic != kSharedFrameMagic)
    {
        setError(error, QStringLiteral("头部 magic 不符"));
        return false;
    }
    if (snapshot.version != kSharedFrameLayoutVersion)
    {
        setError(error, QStringLiteral("头部布局版本不符"));
        return false;
    }
    if (snapshot.generation != generation)
    {
        setError(error, QStringLiteral("头部代号不符"));
        return false;
    }
    if (snapshot.pixelFormat != static_cast<quint32>(SharedFramePixelFormat::Bgra8Premultiplied))
    {
        setError(error, QStringLiteral("头部像素格式不符"));
        return false;
    }
    if (snapshot.width != width || snapshot.height != height)
    {
        setError(error, QStringLiteral("头部帧尺寸不符"));
        return false;
    }
    if (quint64{snapshot.stride} != stride || snapshot.flags != 0 ||
        snapshot.slotBytes != stride * quint64{height})
    {
        setError(error, QStringLiteral("头部 stride / 槽大小不符"));
        return false;
    }
    return true;
}

/**
 * @brief 取头部指针。
 * @param view 映射视图起点。
 * @return 头部指针。
 */
SharedFrameHeader* headerOf(void* view)
{
    return static_cast<SharedFrameHeader*>(view);
}

/**
 * @brief 取某个帧槽的起始地址。
 * @param view 映射视图起点。
 * @param slotBytes 单槽字节数（由本端按期望尺寸算出，不取自头部）。
 * @param slot 槽号 0..2。
 * @return 槽起始地址。
 */
uchar* slotPointer(void* view, quint64 slotBytes, quint32 slot)
{
    return static_cast<uchar*>(view) + kSharedFrameHeaderBytes +
           static_cast<qsizetype>(slotBytes) * static_cast<qsizetype>(slot);
}

/**
 * @brief 进程令牌句柄的 RAII 包装：中途分配失败也不会泄漏 `OpenProcessToken` 的句柄。
 */
struct TokenHandle
{
    HANDLE handle{nullptr};  ///< `OpenProcessToken` 返回的句柄

    TokenHandle() = default;
    TokenHandle(const TokenHandle&) = delete;
    TokenHandle& operator=(const TokenHandle&) = delete;

    /// @brief 关闭句柄。
    ~TokenHandle()
    {
        if (handle != nullptr)
        {
            ::CloseHandle(handle);
        }
    }
};

/**
 * @brief 字符串 SID 的 RAII 包装：`ConvertSidToStringSidW` 用 `LocalAlloc` 分配。
 */
struct SidText
{
    LPWSTR text{nullptr};  ///< SID 文本

    SidText() = default;
    SidText(const SidText&) = delete;
    SidText& operator=(const SidText&) = delete;

    /// @brief `LocalFree` 释放 SID 文本。
    ~SidText()
    {
        if (text != nullptr)
        {
            ::LocalFree(text);
        }
    }
};

/**
 * @brief 只允许当前用户访问的安全属性。
 */
struct OwnerOnlySecurity
{
    SECURITY_ATTRIBUTES attributes{};          ///< 传给 CreateFileMappingW 的属性
    PSECURITY_DESCRIPTOR descriptor{nullptr};  ///< SDDL 转出的描述符，析构时释放

    OwnerOnlySecurity() = default;
    OwnerOnlySecurity(const OwnerOnlySecurity&) = delete;
    OwnerOnlySecurity& operator=(const OwnerOnlySecurity&) = delete;

    /// @brief 释放描述符。
    ~OwnerOnlySecurity()
    {
        if (descriptor != nullptr)
        {
            ::LocalFree(descriptor);
        }
    }

    /**
     * @brief 按当前进程令牌的用户 SID 生成「仅此用户可访问」的描述符。
     * @param error 失败原因，可为 nullptr。
     * @return 成功返回 true。
     */
    bool build(QString* error)
    {
        // 句柄与 SID 文本都用 RAII 持有：中间任何一次分配抛异常都不会泄漏
        TokenHandle token;
        if (::OpenProcessToken(::GetCurrentProcess(), TOKEN_QUERY, &token.handle) == 0)
        {
            setError(error, win32ErrorText(QStringLiteral("无法打开进程令牌"), ::GetLastError()));
            return false;
        }
        DWORD needed = 0;
        ::GetTokenInformation(token.handle, TokenUser, nullptr, 0, &needed);
        std::vector<BYTE> buffer(needed);
        BOOL got = FALSE;
        if (needed != 0)
        {
            got = ::GetTokenInformation(token.handle, TokenUser, buffer.data(), needed, &needed);
        }
        const DWORD tokenError = ::GetLastError();
        if (got == FALSE)
        {
            setError(error, win32ErrorText(QStringLiteral("无法读取令牌用户"), tokenError));
            return false;
        }
        const auto* user = reinterpret_cast<const TOKEN_USER*>(buffer.data());
        SidText sid;
        if (::ConvertSidToStringSidW(user->User.Sid, &sid.text) == 0)
        {
            setError(error, win32ErrorText(QStringLiteral("无法转换用户 SID"), ::GetLastError()));
            return false;
        }
        // D:P = 受保护 DACL（不继承）；只有一条 ACE：当前用户 SID 获得全部访问
        const std::wstring sddl = std::wstring(L"D:P(A;;GA;;;") + sid.text + L")";
        if (::ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl.c_str(), SDDL_REVISION_1,
                                                                   &descriptor, nullptr) == 0)
        {
            setError(error, win32ErrorText(QStringLiteral("无法生成安全描述符"), ::GetLastError()));
            return false;
        }
        attributes.nLength = sizeof(attributes);
        attributes.lpSecurityDescriptor = descriptor;
        attributes.bInheritHandle = FALSE;
        return true;
    }
};
}  // namespace

// ---- 读者 ----

/**
 * @brief 读者的内部状态。
 */
struct SharedFrameReader::Impl
{
    MappedRegion region;      ///< 映射句柄与视图
    QString mappingName;      ///< 映射名
    QSize frameSize;          ///< 帧像素尺寸
    quint32 generation{0};    ///< 代号
    quint64 slotBytes{0};     ///< 单槽字节数（本端按尺寸算出）
    quint64 lastSequence{0};  ///< 上次取到的帧序号；0 表示还没取到过
};

std::optional<SharedFrameReader> SharedFrameReader::create(const QString& mappingName,
                                                           QSize frameSize, quint32 generation,
                                                           QString* error)
{
    if (mappingName.isEmpty())
    {
        setError(error, QStringLiteral("映射名为空"));
        return std::nullopt;
    }
    if (!isFrameSizeAllowed(frameSize))
    {
        setError(error, QStringLiteral("帧尺寸 %1×%2 无效或超过上限")
                            .arg(frameSize.width())
                            .arg(frameSize.height()));
        return std::nullopt;
    }
    OwnerOnlySecurity security;
    if (!security.build(error))
    {
        return std::nullopt;
    }

    const quint64 totalBytes = sharedFrameMappingBytes(static_cast<quint32>(frameSize.width()),
                                                       static_cast<quint32>(frameSize.height()));
    auto impl = std::make_unique<Impl>();
    const std::wstring name = mappingName.toStdWString();
    impl->region.handle =
        ::CreateFileMappingW(INVALID_HANDLE_VALUE, &security.attributes, PAGE_READWRITE,
                             static_cast<DWORD>(totalBytes >> 32U),
                             static_cast<DWORD>(totalBytes & 0xFFFFFFFFU), name.c_str());
    const DWORD createError = ::GetLastError();
    if (impl->region.handle == nullptr)
    {
        setError(error, win32ErrorText(QStringLiteral("无法创建共享内存"), createError));
        return std::nullopt;
    }
    if (createError == ERROR_ALREADY_EXISTS)
    {
        // 同名对象已存在：可能是别的进程抢先占名，不接管它的内容与安全描述符
        setError(error, QStringLiteral("共享内存名已被占用"));
        return std::nullopt;
    }
    impl->region.view = ::MapViewOfFile(impl->region.handle, FILE_MAP_ALL_ACCESS, 0, 0,
                                        static_cast<SIZE_T>(totalBytes));
    if (impl->region.view == nullptr)
    {
        setError(error, win32ErrorText(QStringLiteral("无法映射共享内存"), ::GetLastError()));
        return std::nullopt;
    }

    impl->mappingName = mappingName;
    impl->frameSize = frameSize;
    impl->generation = generation;
    impl->slotBytes = quint64{static_cast<quint32>(frameSize.width())} * kSharedFrameBytesPerPixel *
                      static_cast<quint32>(frameSize.height());

    // 先写非原子字段，再在原位构造三个原子量（新映射全为 0，构造只是让对象生命周期合法）
    HeaderSnapshot snapshot{};
    snapshot.magic = kSharedFrameMagic;
    snapshot.version = kSharedFrameLayoutVersion;
    snapshot.generation = generation;
    snapshot.pixelFormat = static_cast<quint32>(SharedFramePixelFormat::Bgra8Premultiplied);
    snapshot.width = static_cast<quint32>(frameSize.width());
    snapshot.height = static_cast<quint32>(frameSize.height());
    snapshot.stride = static_cast<quint32>(frameSize.width()) * kSharedFrameBytesPerPixel;
    snapshot.flags = 0;
    snapshot.slotBytes = impl->slotBytes;
    std::memcpy(impl->region.view, &snapshot, sizeof(snapshot));
    SharedFrameHeader* header = headerOf(impl->region.view);
    new (&header->published) std::atomic<quint64>(0);
    new (&header->readerSlot) std::atomic<quint32>(kSharedFrameNoSlot);
    new (&header->writerAlive) std::atomic<quint32>(0);
    std::atomic_thread_fence(std::memory_order_seq_cst);

    qCDebug(lcSharedFrame) << "mapping created" << frameSize << "generation" << generation;
    return SharedFrameReader(std::move(impl));
}

SharedFrameReader::SharedFrameReader(std::unique_ptr<Impl> impl) : m_impl(std::move(impl))
{
}

SharedFrameReader::SharedFrameReader(SharedFrameReader&& other) noexcept = default;

SharedFrameReader& SharedFrameReader::operator=(SharedFrameReader&& other) noexcept = default;

SharedFrameReader::~SharedFrameReader() = default;

QString SharedFrameReader::mappingName() const
{
    return m_impl != nullptr ? m_impl->mappingName : QString();
}

QSize SharedFrameReader::frameSize() const
{
    return m_impl != nullptr ? m_impl->frameSize : QSize();
}

quint32 SharedFrameReader::generation() const
{
    return m_impl != nullptr ? m_impl->generation : 0U;
}

std::optional<QImage> SharedFrameReader::takeLatest()
{
    if (m_impl == nullptr || m_impl->region.view == nullptr)
    {
        return std::nullopt;
    }
    void* view = m_impl->region.view;
    // 头部可能被对端写坏：先拷快照再比对，不按头里的尺寸读内存
    if (!snapshotMatches(readSnapshot(view), m_impl->frameSize, m_impl->generation, nullptr))
    {
        return std::nullopt;
    }
    SharedFrameHeader* header = headerOf(view);

    for (qint32 attempt = 0; attempt < kMaxReadAttempts; ++attempt)
    {
        const quint64 published = header->published.load(std::memory_order_acquire);
        const quint64 sequence = publishedSequence(published);
        const quint32 slot = publishedSlot(published);
        if (sequence == 0 || sequence <= m_impl->lastSequence ||
            slot >= static_cast<quint32>(kSharedFrameSlotCount))
        {
            // 前一次重试可能已登记过槽号：提前返回前复位，不让旧登记一直占着一个槽
            header->readerSlot.store(kSharedFrameNoSlot, std::memory_order_release);
            return std::nullopt;
        }
        // 先登记持有的槽，再复核发布字没变：两步都是 seq_cst，与写者「发布 → 读 readerSlot」
        // 构成全序，复核通过即说明写者之后选槽必然看得到本次登记，不会改写这个槽
        header->readerSlot.store(slot, std::memory_order_seq_cst);
        if (header->published.load(std::memory_order_seq_cst) != published)
        {
            continue;
        }

        const QSize size = m_impl->frameSize;
        // 像素缓冲从进程内池里取：同一尺寸的帧复用同一块内存，不再每帧重新分配像素缓冲
        QImage image = sharedFrameBufferPool().acquire(size, QImage::Format_ARGB32_Premultiplied);
        if (image.isNull())
        {
            header->readerSlot.store(kSharedFrameNoSlot, std::memory_order_release);
            return std::nullopt;
        }
        const qsizetype stride = static_cast<qsizetype>(size.width()) * kSharedFrameBytesPerPixel;
        const uchar* source = slotPointer(view, m_impl->slotBytes, slot);
        for (qint32 row = 0; row < size.height(); ++row)
        {
            std::memcpy(image.scanLine(row), source + stride * row, static_cast<size_t>(stride));
        }
        header->readerSlot.store(kSharedFrameNoSlot, std::memory_order_release);
        m_impl->lastSequence = sequence;
        return image;
    }
    // 写者在重试期间持续换槽：放弃本轮，复位登记，等下一次轮询
    header->readerSlot.store(kSharedFrameNoSlot, std::memory_order_release);
    return std::nullopt;
}

// ---- 写者 ----

/**
 * @brief 写者的内部状态。
 */
struct SharedFrameWriter::Impl
{
    MappedRegion region;   ///< 映射句柄与视图
    QSize frameSize;       ///< 帧像素尺寸
    quint64 slotBytes{0};  ///< 单槽字节数（本端按尺寸算出）
    quint64 sequence{0};   ///< 最近发布的帧序号
};

std::optional<SharedFrameWriter> SharedFrameWriter::open(const QString& mappingName,
                                                         QSize expectedSize,
                                                         quint32 expectedGeneration, QString* error)
{
    if (mappingName.isEmpty())
    {
        setError(error, QStringLiteral("映射名为空"));
        return std::nullopt;
    }
    if (!isFrameSizeAllowed(expectedSize))
    {
        setError(error, QStringLiteral("帧尺寸 %1×%2 无效或超过上限")
                            .arg(expectedSize.width())
                            .arg(expectedSize.height()));
        return std::nullopt;
    }
    const quint64 totalBytes = sharedFrameMappingBytes(static_cast<quint32>(expectedSize.width()),
                                                       static_cast<quint32>(expectedSize.height()));

    auto impl = std::make_unique<Impl>();
    const std::wstring name = mappingName.toStdWString();
    impl->region.handle = ::OpenFileMappingW(FILE_MAP_READ | FILE_MAP_WRITE, FALSE, name.c_str());
    if (impl->region.handle == nullptr)
    {
        setError(error, win32ErrorText(QStringLiteral("无法打开共享内存"), ::GetLastError()));
        return std::nullopt;
    }
    // 只映射期望尺寸对应的字节数：节区比它小时映射直接失败，不会越界
    impl->region.view = ::MapViewOfFile(impl->region.handle, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0,
                                        static_cast<SIZE_T>(totalBytes));
    if (impl->region.view == nullptr)
    {
        setError(error, win32ErrorText(QStringLiteral("无法映射共享内存"), ::GetLastError()));
        return std::nullopt;
    }
    if (!snapshotMatches(readSnapshot(impl->region.view), expectedSize, expectedGeneration, error))
    {
        return std::nullopt;
    }

    impl->frameSize = expectedSize;
    impl->slotBytes = quint64{static_cast<quint32>(expectedSize.width())} *
                      kSharedFrameBytesPerPixel * static_cast<quint32>(expectedSize.height());
    // 接着已有序号往后发：辅助进程重启后重新打开同一块映射，读者只认更大的序号
    impl->sequence =
        publishedSequence(headerOf(impl->region.view)->published.load(std::memory_order_acquire));
    return SharedFrameWriter(std::move(impl));
}

SharedFrameWriter::SharedFrameWriter(std::unique_ptr<Impl> impl) : m_impl(std::move(impl))
{
}

SharedFrameWriter::SharedFrameWriter(SharedFrameWriter&& other) noexcept = default;

SharedFrameWriter& SharedFrameWriter::operator=(SharedFrameWriter&& other) noexcept = default;

SharedFrameWriter::~SharedFrameWriter() = default;

QSize SharedFrameWriter::frameSize() const
{
    return m_impl != nullptr ? m_impl->frameSize : QSize();
}

quint64 SharedFrameWriter::sequence() const
{
    return m_impl != nullptr ? m_impl->sequence : 0;
}

bool SharedFrameWriter::publish(const QImage& frame)
{
    if (m_impl == nullptr || m_impl->region.view == nullptr || frame.size() != m_impl->frameSize)
    {
        return false;
    }
    const QImage pixels = frame.format() == QImage::Format_ARGB32_Premultiplied
                              ? frame
                              : frame.convertToFormat(QImage::Format_ARGB32_Premultiplied);
    if (pixels.isNull())
    {
        return false;
    }
    void* view = m_impl->region.view;
    SharedFrameHeader* header = headerOf(view);

    // 选槽：避开当前已发布的槽与读者登记的槽，三个槽里总剩一个
    const quint64 current = header->published.load(std::memory_order_seq_cst);
    const quint32 reader = header->readerSlot.load(std::memory_order_seq_cst);
    const bool hasPublished = publishedSequence(current) != 0;
    quint32 slot = 0;
    for (quint32 candidate = 0; candidate < static_cast<quint32>(kSharedFrameSlotCount);
         ++candidate)
    {
        if ((hasPublished && candidate == publishedSlot(current)) || candidate == reader)
        {
            continue;
        }
        slot = candidate;
        break;
    }

    const QSize size = m_impl->frameSize;
    const qsizetype stride = static_cast<qsizetype>(size.width()) * kSharedFrameBytesPerPixel;
    uchar* target = slotPointer(view, m_impl->slotBytes, slot);
    for (qint32 row = 0; row < size.height(); ++row)
    {
        std::memcpy(target + stride * row, pixels.constScanLine(row), static_cast<size_t>(stride));
    }

    ++m_impl->sequence;
    header->published.store(makePublished(m_impl->sequence, slot), std::memory_order_seq_cst);
    header->writerAlive.fetch_add(1U, std::memory_order_relaxed);
    return true;
}
}  // namespace my_dock::ipc
