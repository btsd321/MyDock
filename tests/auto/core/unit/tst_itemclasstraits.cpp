/**
 * @file   tst_itemclasstraits.cpp
 * @brief  ItemClass 能力表的完整性与内容用例。
 *
 * @details
 * 能力表用 `constexpr switch` 实现，新增 `ItemClass` 变体时编译器不会提醒「漏了 case」，
 * 因此这里用「清单 + 期望表」双向校验：
 * - 清单长度由 `ItemClass::Count` 哨兵在编译期钉住（`ItemClassTraits.hpp` 的 static_assert）；
 * - 期望表按类型查找，缺失任何一个清单成员都直接失败；
 * - 逐字段 QCOMPARE，能力表新增字段时用例必须同步补断言，不会被静默忽略。
 */
#include <QSet>
#include <QString>
#include <QStringLiteral>

#include <QtTest/QtTest>

#include "core/DockItem.hpp"
#include "core/ItemClassTraits.hpp"

namespace
{
using my_dock::core::ItemClass;
using my_dock::core::itemClassFromString;
using my_dock::core::itemClassToString;
using my_dock::core::ItemClassTraits;
using my_dock::core::ItemIconKind;
using my_dock::core::kAllItemClasses;
using my_dock::core::traitsOf;

/**
 * @brief 一条期望值：把某个 ItemClass 的全部能力写死，便于逐字段比较。
 */
struct Expectation
{
    ItemClass itemClass;     ///< 被测类型
    const char* name;        ///< 类型名，仅用于失败信息
    ItemClassTraits traits;  ///< 期望能力
};

/**
 * @brief 在期望表里查找某类型。
 * @param expectations 期望表。
 * @param itemClass 待查找类型。
 * @return 找到返回指针，缺失返回 nullptr（用例据此失败）。
 */
const Expectation* findExpectation(const QList<Expectation>& expectations, ItemClass itemClass)
{
    for (const Expectation& expectation : expectations)
    {
        if (expectation.itemClass == itemClass)
        {
            return &expectation;
        }
    }
    return nullptr;
}
}  // namespace

// 关键类型的能力在编译期钉死：有人改动表内容会直接编译失败
static_assert(traitsOf(ItemClass::App).runningIndicator);
static_assert(traitsOf(ItemClass::App).requiresTarget);
static_assert(!traitsOf(ItemClass::Separator).launchable);
static_assert(traitsOf(ItemClass::Separator).paintsAsDivider);
static_assert(traitsOf(ItemClass::Recycle).needsRecycleMonitor);
static_assert(traitsOf(ItemClass::Folder).holdsChildren);
static_assert(!traitsOf(ItemClass::Launchpad).editableChild);
static_assert(traitsOf(ItemClass::Launchpad).icon == ItemIconKind::LaunchPadGrid);
static_assert(kAllItemClasses.size() == static_cast<std::size_t>(ItemClass::Count));

/**
 * @brief 能力表用例：完整性、字段内容与字符串映射。
 */
class ItemClassTraitsTest : public QObject
{
    Q_OBJECT

private slots:
    /**
     * @brief 清单里的每个类型都必须在期望表里有条目，且逐字段一致。
     */
    void traits_matchesExpectationsForEveryChecklistEntry();

    /**
     * @brief kAllItemClasses 必须覆盖全部枚举值且不重复。
     */
    void checklist_coversEveryClassOnce();

    /**
     * @brief 类型字符串映射必须可往返，且没有两个类型共用同一标识。
     */
    void stringMapping_roundTrips();

    /**
     * @brief 语义字段的互斥关系：只有 Folder 容纳子条目、只有 App 有运行指示。
     */
    void exclusivity_semanticFields();
};

void ItemClassTraitsTest::traits_matchesExpectationsForEveryChecklistEntry()
{
    // 用具名赋值构造期望值：顺序与 traitsOf 一致，新增能力字段时不会因位置初始化静默错位
    const auto makeExpectation = [](ItemClass itemClass, const char* name, const auto& configure)
    {
        Expectation expectation{itemClass, name, {}};
        configure(expectation.traits);
        return expectation;
    };

    const QList<Expectation> expectations = {
        makeExpectation(ItemClass::App, "App",
                        [](ItemClassTraits& traits)
                        {
                            traits.launchable = true;
                            traits.editableChild = true;
                            traits.userAddable = true;
                            traits.runningIndicator = true;
                            traits.requiresTarget = true;
                            traits.icon = ItemIconKind::Shell;
                        }),
        makeExpectation(ItemClass::Url, "Url",
                        [](ItemClassTraits& traits)
                        {
                            traits.launchable = true;
                            traits.editableChild = true;
                            traits.userAddable = true;
                            traits.requiresTarget = true;
                            traits.icon = ItemIconKind::Shell;
                        }),
        makeExpectation(ItemClass::Folder, "Folder",
                        [](ItemClassTraits& traits)
                        {
                            traits.launchable = true;
                            traits.editableChild = true;
                            traits.userAddable = true;
                            traits.holdsChildren = true;
                            traits.icon = ItemIconKind::Shell;
                        }),
        makeExpectation(ItemClass::Separator, "Separator",
                        [](ItemClassTraits& traits)
                        {
                            traits.editableChild = true;
                            traits.userAddable = true;
                            traits.paintsAsDivider = true;
                            traits.icon = ItemIconKind::Divider;
                        }),
        makeExpectation(ItemClass::Recycle, "Recycle",
                        [](ItemClassTraits& traits)
                        {
                            traits.launchable = true;
                            traits.needsRecycleMonitor = true;
                            traits.icon = ItemIconKind::RecycleBin;
                        }),
        makeExpectation(ItemClass::Power, "Power",
                        [](ItemClassTraits& traits)
                        {
                            traits.launchable = true;
                            traits.icon = ItemIconKind::PowerFallback;
                        }),
        makeExpectation(ItemClass::Widget, "Widget",
                        [](ItemClassTraits& traits)
                        {
                            traits.launchable = true;
                            traits.icon = ItemIconKind::Shell;
                        }),
        makeExpectation(ItemClass::StartMenu, "StartMenu",
                        [](ItemClassTraits& traits)
                        {
                            traits.launchable = true;
                            traits.icon = ItemIconKind::Shell;
                        }),
        makeExpectation(ItemClass::Launchpad, "Launchpad",
                        [](ItemClassTraits& traits)
                        {
                            traits.launchable = true;
                            traits.icon = ItemIconKind::LaunchPadGrid;
                        }),
    };
    // 期望表自身不能有重复类型
    QSet<qint32> expectedKeys;
    for (const Expectation& expectation : expectations)
    {
        QVERIFY2(!expectedKeys.contains(static_cast<qint32>(expectation.itemClass)),
                 "期望表出现重复类型");
        expectedKeys.insert(static_cast<qint32>(expectation.itemClass));
    }

    // 清单里的每个类型都必须有期望值；漏写期望会在这里失败
    for (const ItemClass itemClass : kAllItemClasses)
    {
        const Expectation* expectation = findExpectation(expectations, itemClass);
        QVERIFY2(expectation != nullptr,
                 qPrintable(QStringLiteral("kAllItemClasses 里的类型缺少期望值：%1")
                                .arg(itemClassToString(itemClass))));

        const ItemClassTraits actual = traitsOf(itemClass);
        const QString failure =
            QStringLiteral("%1 的能力与期望不一致").arg(QString::fromLatin1(expectation->name));
        QVERIFY2(actual.launchable == expectation->traits.launchable,
                 qPrintable(failure + QStringLiteral("：launchable")));
        QVERIFY2(actual.editableChild == expectation->traits.editableChild,
                 qPrintable(failure + QStringLiteral("：editableChild")));
        QVERIFY2(actual.userAddable == expectation->traits.userAddable,
                 qPrintable(failure + QStringLiteral("：userAddable")));
        QVERIFY2(actual.runningIndicator == expectation->traits.runningIndicator,
                 qPrintable(failure + QStringLiteral("：runningIndicator")));
        QVERIFY2(actual.requiresTarget == expectation->traits.requiresTarget,
                 qPrintable(failure + QStringLiteral("：requiresTarget")));
        QVERIFY2(actual.holdsChildren == expectation->traits.holdsChildren,
                 qPrintable(failure + QStringLiteral("：holdsChildren")));
        QVERIFY2(actual.paintsAsDivider == expectation->traits.paintsAsDivider,
                 qPrintable(failure + QStringLiteral("：paintsAsDivider")));
        QVERIFY2(actual.needsRecycleMonitor == expectation->traits.needsRecycleMonitor,
                 qPrintable(failure + QStringLiteral("：needsRecycleMonitor")));

        QVERIFY2(actual.icon == expectation->traits.icon,
                 qPrintable(failure + QStringLiteral("：icon")));
    }
}

void ItemClassTraitsTest::checklist_coversEveryClassOnce()
{
    QSet<qint32> seen;
    for (const ItemClass itemClass : kAllItemClasses)
    {
        const qint32 key = static_cast<qint32>(itemClass);
        QVERIFY2(!seen.contains(key), "kAllItemClasses 出现重复类型");
        seen.insert(key);
    }
    // 清单长度与枚举哨兵的一致性由头文件 static_assert 保证；
    // 这里再确认哨兵之前的每个值都确实出现在清单里
    for (qint32 value = 0; value < static_cast<qint32>(ItemClass::Count); ++value)
    {
        QVERIFY2(seen.contains(value),
                 qPrintable(QStringLiteral("kAllItemClasses 缺少枚举值 %1").arg(value)));
    }
}

void ItemClassTraitsTest::stringMapping_roundTrips()
{
    QSet<QString> identifiers;
    for (const ItemClass itemClass : kAllItemClasses)
    {
        const QString text = itemClassToString(itemClass);
        QVERIFY2(!text.isEmpty(), "类型标识不能为空");
        QVERIFY2(!identifiers.contains(text),
                 qPrintable(QStringLiteral("类型标识重复：%1").arg(text)));
        identifiers.insert(text);
        QVERIFY2(itemClassFromString(text) == itemClass,
                 qPrintable(QStringLiteral("往返失败：%1").arg(text)));
    }
}

void ItemClassTraitsTest::exclusivity_semanticFields()
{
    for (const ItemClass itemClass : kAllItemClasses)
    {
        const ItemClassTraits traits = traitsOf(itemClass);
        if (traits.holdsChildren)
        {
            QVERIFY2(itemClass == ItemClass::Folder, "只有 Folder 可以容纳子条目");
            QVERIFY(traits.editableChild);
            QVERIFY(!traits.requiresTarget);
        }
        if (traits.runningIndicator)
        {
            QVERIFY2(itemClass == ItemClass::App, "只有 App 参与运行指示");
        }
        if (traits.paintsAsDivider)
        {
            QVERIFY2(itemClass == ItemClass::Separator, "只有 Separator 画成竖线");
            QVERIFY(!traits.launchable);
        }
        if (traits.needsRecycleMonitor)
        {
            QVERIFY2(itemClass == ItemClass::Recycle, "只有 Recycle 需要回收站监听");
        }
    }
}

QTEST_GUILESS_MAIN(ItemClassTraitsTest)

#include "tst_itemclasstraits.moc"
