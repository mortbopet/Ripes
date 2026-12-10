#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest/QTest>

class tst_CLIMemory : public QObject {
  Q_OBJECT

  void check(const QStringList &options, bool valid) {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QFile source(directory.filePath("program.s"));
    QVERIFY(source.open(QIODevice::WriteOnly));
    source.write(".data\nvalues: .word 7, -8\nresult: .word 0\n.text\n"
                 "li t0,42\nla t1,result\nsw t0,0(t1)\nli a7,93\necall\n");
    source.close();
    const auto output = directory.filePath("report.json");
    const QStringList arguments{
        "--mode", "cli",     "--t",    "asm",      "--src", source.fileName(),
        "--proc", "RV32_SS", "--json", "--output", output,  "--timeout",
        "5000"};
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
      const auto diagnostics =
          process.readAllStandardOutput() + process.readAllStandardError();
      QVERIFY(diagnostics.contains("memory dump specification"));
      return;
    }
    QCOMPARE(process.exitCode(), 0);
    QFile report(output);
    QVERIFY(report.open(QIODevice::ReadOnly));
    const auto memory =
        QJsonDocument::fromJson(report.readAll()).object()["mem"].toObject();
    QCOMPARE(memory["values"].toArray(), QJsonArray({"7", "4294967288"}));
    QCOMPARE(memory["result"].toArray(), QJsonArray({"42"}));
    QVERIFY(memory.contains("absent"));
    QVERIFY(memory["absent"].isNull());
  }

private slots:
  void memoryAfterExecution() {
    check(
        {"--memdump", "values:2", "--memdump", "result", "--memdump", "absent"},
        true);
  }

  void rejectsInvalidSpecifications() {
    for (const auto &spec : {"", "values:", "values:0", "values:-1",
                             "values:bad", "values:65537", "values:1:2"})
      check({"--memdump", spec}, false);
    check({"--memdump", "values", "--memdump", "values:2"}, false);
  }
};

QTEST_GUILESS_MAIN(tst_CLIMemory)
#include "tst_cli_memory.moc"
