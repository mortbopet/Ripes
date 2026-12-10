#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest/QTest>

class tst_CLICycles : public QObject {
  Q_OBJECT

  void check(const QByteArray &source, const QString &processor,
             const QStringList &options, bool valid, const QString &reason = {},
             int cycles = -1) {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QFile input(directory.filePath("program.s"));
    QVERIFY(input.open(QIODevice::WriteOnly));
    input.write(source);
    input.close();
    const auto output = directory.filePath("report.json");
    QStringList arguments{
        "--mode",         "cli",       "--t",     "asm",    "--src",
        input.fileName(), "--proc",    processor, "--json", "--output",
        output,           "--timeout", "5000"};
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
      // Existing CLI option errors are printed before the event loop starts.
      // Assert rejection without changing that exit-status behavior here.
      QVERIFY(!QFile::exists(output));
      const auto diagnostics =
          process.readAllStandardOutput() + process.readAllStandardError();
      QVERIFY(diagnostics.contains("Invalid max-cycles value"));
      return;
    }
    QCOMPARE(process.exitCode(), 0);
    QFile report(output);
    QVERIFY(report.open(QIODevice::ReadOnly));
    const auto json = QJsonDocument::fromJson(report.readAll()).object();
    if (reason.isEmpty()) {
      QVERIFY(!json.contains("run"));
    } else {
      QCOMPARE(json["run"].toObject()["reason"].toString(), reason);
      if (cycles >= 0)
        QCOMPARE(json["run"].toObject()["cycles"].toInt(), cycles);
    }
  }

private slots:
  void exactBound() {
    for (const auto &processor : {"RV32_SS", "RV32_5S", "RV32_5MC_2M",
                                  "RV32_6S_DUAL", "RV32_ISS", "RV64_SS"})
      for (const auto limit : {1, 8, 31})
        check("loop: j loop\n", processor,
              {"--max-cycles", QString::number(limit)}, true, "max_cycles",
              limit);
  }

  void completionBeforeBound() {
    check("li a7,93\necall\n", "RV32_SS", {"--max-cycles", "100"}, true,
          "finished");
  }

  void otherStopIsNotCompletion() {
    check("li a7,999\necall\nloop: j loop\n", "RV32_SS",
          {"--max-cycles", "100"}, true, "stopped");
  }

  void defaultAndZeroRemainUnbounded() {
    for (const QStringList &options :
         {QStringList{}, QStringList{"--max-cycles", "0"}})
      check("li a7,93\necall\n", "RV32_SS", options, true);
  }

  void rejectsInvalidLimits() {
    for (const auto &value : {"-1", "bad", "18446744073709551616"})
      check("nop\n", "RV32_SS", {"--max-cycles", value}, false);
  }
};

QTEST_GUILESS_MAIN(tst_CLICycles)
#include "tst_cli_cycles.moc"
