#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QTemporaryDir>
#include <QtTest/QTest>

class tst_CLIErrors : public QObject {
  Q_OBJECT

  void check(const QByteArray &source, const QString &status, bool toFile,
             bool missing = false, const QString &type = "asm") {
    QTemporaryDir directory;
    QVERIFY(directory.isValid());
    QFile input(directory.filePath("program.s"));
    if (!missing) {
      QVERIFY(input.open(QIODevice::WriteOnly));
      input.write(source);
      input.close();
    }
    const auto output = directory.filePath("report.json");
    QStringList arguments{
        "--mode", "cli",     "--t",    type,        "--src", input.fileName(),
        "--proc", "RV32_SS", "--json", "--timeout", "20",    "-v"};
    if (toFile)
      arguments << "--output" << output;
    QProcess process;
    process.start(QString::fromUtf8(RIPES_CLI_BINARY), arguments);
    QVERIFY(process.waitForStarted());
    if (!process.waitForFinished(10000)) {
      process.kill();
      process.waitForFinished();
      QFAIL("CLI did not finish within the test timeout");
    }
    QCOMPARE(process.exitStatus(), QProcess::NormalExit);
    QCOMPARE(process.exitCode(), status == "ok" ? 0 : 1);
    QByteArray bytes;
    if (toFile) {
      QFile report(output);
      QVERIFY(report.open(QIODevice::ReadOnly));
      bytes = report.readAll();
    } else {
      bytes = process.readAllStandardOutput();
    }
    QJsonParseError error;
    const auto document = QJsonDocument::fromJson(bytes, &error);
    QCOMPARE(error.error, QJsonParseError::NoError);
    QVERIFY(document.isObject());
    const auto result = document.object();
    QCOMPARE(result["status"].toString(), status);
    if (status == "assembly_error") {
      QVERIFY(!result["errors"].toArray().isEmpty());
      const auto diagnostic = result["errors"].toArray()[0].toObject();
      QCOMPARE(diagnostic["line"].toInt(), 3);
      QVERIFY(!diagnostic["message"].toString().isEmpty());
    }
    if (status == "timeout")
      QCOMPARE(result["timeout_ms"].toInt(), 20);
    if (missing)
      QCOMPARE(result["kind"].toString(), QString("source_open_failed"));
  }

private slots:
  void assemblerLocationsAndOutputDestinations() {
    for (const auto &ending :
         {QByteArray("\n"), QByteArray("\r\n"), QByteArray("\r")}) {
      auto source = QByteArray(".text\n\naddi a0,a1\n");
      source.replace("\n", ending);
      for (const bool toFile : {false, true})
        check(source, "assembly_error", toFile);
    }
  }

  void missingInput() {
    check({}, "input_error", true, true);
    check({}, "input_error", false, true);
  }

  void invalidElf() {
    check("not an ELF file", "input_error", true, false, "elf");
  }
  void wallClockTimeout() { check("loop: j loop\n", "timeout", true); }
  void successfulRun() { check("li a7,93\necall\n", "ok", true); }
};

QTEST_GUILESS_MAIN(tst_CLIErrors)
#include "tst_cli_errors.moc"
