#include "utils/system/TimezoneOptions.h"

#include <QtTest>
#include <QCoreApplication>

namespace {

// WIP đã bỏ TimezoneOptions::indexOf (AppDefaultsQml tự tra cứu model);
// test giữ phép tra cứu cục bộ để khóa ánh xạ bảng mà không phục hồi API cũ.
int indexOfIana(const QString &iana)
{
    const QString norm = TimezoneOptions::normalizeAlias(iana);
    const auto list = TimezoneOptions::entries();
    for (int i = 0; i < list.size(); ++i) {
        if (list.at(i).second == norm)
            return i;
    }
    return -1;
}

} // namespace

// Bảng timezone là single source of truth cho dropdown Settings,
// migration DB legacy và lookup index — test khóa số lượng, ánh xạ
// Etc/GMT đảo dấu và fallback, tránh drift khi thêm/sửa múi giờ.
class TestTimezoneOptions : public QObject
{
    Q_OBJECT

private slots:
    void tableShape()
    {
        const auto list = TimezoneOptions::entries();
        QCOMPARE(list.size(), 27);
        QCOMPARE(list.first().first, QStringLiteral("UTC-12"));
        QCOMPARE(list.first().second, QStringLiteral("Etc/GMT+12"));
        QCOMPARE(list.last().first, QStringLiteral("UTC+12"));
        QCOMPARE(list.last().second, QStringLiteral("Etc/GMT-12"));
        // VN kiosk default zone must be present and map to Asia/Ho_Chi_Minh.
        QCOMPARE(indexOfIana(QStringLiteral("Asia/Ho_Chi_Minh")), 21);
    }

    void invertedEtcGmtSign()
    {
        QCOMPARE(indexOfIana(QStringLiteral("Etc/GMT-7")), 20);
        QCOMPARE(indexOfIana(QStringLiteral("Etc/GMT")), 12);
        QCOMPARE(indexOfIana(QStringLiteral("Asia/Kolkata")), 18);
        QCOMPARE(indexOfIana(QStringLiteral("UTC+7")), -1); // legacy label, không phải IANA
    }

    void utcAliasNormalization()
    {
        QCOMPARE(TimezoneOptions::normalizeAlias(QStringLiteral("UTC")), QStringLiteral("Etc/GMT"));
        QCOMPARE(TimezoneOptions::normalizeAlias(QStringLiteral("Etc/UTC")), QStringLiteral("Etc/GMT"));
        QCOMPARE(TimezoneOptions::normalizeAlias(QStringLiteral("GMT")), QStringLiteral("Etc/GMT"));
        QCOMPARE(TimezoneOptions::normalizeAlias(QStringLiteral("Etc/GMT-7")),
                 QStringLiteral("Etc/GMT-7"));
    }

    void modelWithKnownSystemHasNoExtraRow()
    {
        const QVariantList model = TimezoneOptions::modelWithSystem(QStringLiteral("Etc/GMT-7"));
        QCOMPARE(model.size(), 27);
        QCOMPARE(model.at(20).toMap().value(QStringLiteral("label")).toString(),
                 QStringLiteral("UTC+7 (Etc/GMT-7)"));
        QCOMPARE(model.at(21).toMap().value(QStringLiteral("label")).toString(),
                 QStringLiteral("Ho Chi Minh (UTC+7)"));
        // Ho Chi Minh is a real entry, not a "System (...)" fallback.
        QCOMPARE(model.at(21).toMap().value(QStringLiteral("value")).toString(),
                 QStringLiteral("Asia/Ho_Chi_Minh"));
    }

    void modelWithUnknownSystemPrependsEntry()
    {
        const QVariantList model =
            TimezoneOptions::modelWithSystem(QStringLiteral("Asia/Tokyo"));
        QCOMPARE(model.size(), 28);
        QCOMPARE(model.first().toMap().value(QStringLiteral("value")).toString(),
                 QStringLiteral("Asia/Tokyo"));
        QVERIFY(model.first().toMap().value(QStringLiteral("label")).toString()
                    .startsWith(QStringLiteral("System (")));
    }
};

QTEST_MAIN(TestTimezoneOptions)
#include "timezone_options_test.moc"
