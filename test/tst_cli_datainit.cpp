#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest/QTest>

class tst_CLIDataInit : public QObject {
  Q_OBJECT

  void check(const QString &processor, const QStringList &options, bool valid,
             const QString &diagnostic = {}) {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QFile source(directory.filePath("program.s"));
    QVERIFY(source.open(QIODevice::WriteOnly));
    QByteArray program(
        ".data\nvalues: .word 1,2\ntail: .word 3\n.text\n"
        "lw a0,0(t0)\nlw a1,4(t0)\nlw a2,8(t0)\nli a7,93\necall\n");
    if (processor.startsWith("RV64"))
      program.replace("lw ", "lwu ");
    source.write(program);
    source.close();
    const auto output = directory.filePath("report.json");
    const QStringList arguments{"--mode",    "cli",
                                "--t",       "asm",
                                "--src",     source.fileName(),
                                "--proc",    processor,
                                "--json",    "--regs",
                                "--output",  output,
                                "--reginit", "gpr:5=0x10000000",
                                "--timeout", "5000"};
    QProcess process;
    process.start(QString::fromUtf8(RIPES_CLI_BINARY), arguments + options);
    QVERIFY(process.waitForStarted());
    if (!process.waitForFinished(10000)) {
      process.kill();
      process.waitForFinished();
      QFAIL("CLI did not finish within the test timeout");
    }
    QCOMPARE(process.exitStatus(), QProcess::NormalExit);
    if (!valid) {
      QVERIFY(!QFile::exists(output));
      const auto text =
          process.readAllStandardOutput() + process.readAllStandardError();
      QVERIFY(text.contains(diagnostic.toUtf8()));
      return;
    }
    QCOMPARE(process.exitCode(), 0);
    QFile report(output);
    QVERIFY(report.open(QIODevice::ReadOnly));
    const auto registers = QJsonDocument::fromJson(report.readAll())
                               .object()["registers"]
                               .toObject();
    QCOMPARE(registers["x10"].toVariant().toULongLong(), 7ULL);
    QCOMPARE(registers["x11"].toVariant().toULongLong(), 4294967288ULL);
    QCOMPARE(registers["x12"].toVariant().toULongLong(), 4294967295ULL);
  }

private slots:
  void initializesBeforeFirstLoad() {
    for (const auto &processor :
         {"RV32_SS", "RV64_SS", "RV32_5S", "RV32_5MC_2M", "RV32_ISS"})
      check(processor,
            {"--datainit", "values=0b111,-8", "--datainit", "tail=0xffffffff"},
            true);
  }

  void rejectsInvalidValues() {
    for (const auto &spec :
         {"values=", "values=bad", "values=1,", "=1", "values=4294967296",
          "values=-2147483649", "values=0b2"})
      check("RV32_SS", {"--datainit", spec}, false, "--datainit");
    check("RV32_SS", {"--datainit", "values=1", "--datainit", "values=2"},
          false, "repeated --datainit");
    check("RV32_SS", {"--datainit", "absent=1"}, false, "Unknown symbol");
  }
};

QTEST_GUILESS_MAIN(tst_CLIDataInit)
#include "tst_cli_datainit.moc"
