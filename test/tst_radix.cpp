#include <QtTest/QTest>

#include "radix.h"

using namespace Ripes;

class tst_Radix : public QObject {
  Q_OBJECT

private slots:
  void decimal_data() {
    QTest::addColumn<QString>("text");
    QTest::addColumn<qulonglong>("expected");
    QTest::addColumn<bool>("valid");
    QTest::newRow("negative")
        << QStringLiteral("-8") << qulonglong(VInt(-8)) << true;
    QTest::newRow("negative-one")
        << QStringLiteral("-1") << qulonglong(VInt(-1)) << true;
    QTest::newRow("signed-minimum") << QStringLiteral("-2147483648")
                                    << qulonglong(VInt(-2147483648LL)) << true;
    QTest::newRow("zero") << QStringLiteral("0") << qulonglong(0) << true;
    QTest::newRow("positive") << QStringLiteral("8") << qulonglong(8) << true;
    QTest::newRow("unsigned-maximum")
        << QStringLiteral("4294967295") << qulonglong(0xffffffff) << true;
    QTest::newRow("hex") << QStringLiteral("0xfffffff8")
                         << qulonglong(0xfffffff8) << true;
    QTest::newRow("binary")
        << QStringLiteral("0b1000") << qulonglong(8) << true;
    QTest::newRow("negative-overflow")
        << QStringLiteral("-2147483649") << qulonglong(0) << false;
    QTest::newRow("unsigned-overflow")
        << QStringLiteral("4294967296") << qulonglong(0) << false;
  }

  void decimal() {
    QFETCH(QString, text);
    QFETCH(qulonglong, expected);
    QFETCH(bool, valid);
    bool ok = false;
    const auto result = decodeRadixValue(text, &ok);
    QCOMPARE(ok, valid);
    if (valid)
      QCOMPARE(qulonglong(result), expected);
  }
};

QTEST_GUILESS_MAIN(tst_Radix)
#include "tst_radix.moc"
