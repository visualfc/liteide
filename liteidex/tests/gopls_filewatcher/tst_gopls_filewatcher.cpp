#include "goplsclient.h"
#include "goplsfilewatcher.h"

#include <QDir>
#include <QSaveFile>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QUrl>
#include <QtTest>

static bool writeFile(const QString &path, const QByteArray &data)
{
    QSaveFile file(path);
    return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
}

static QString fileUri(const QString &path)
{
    return QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded);
}

static QJsonObject registration(const QString &id, const QJsonArray &watchers)
{
    return QJsonObject{{"id",id},{"method",GoplsFileWatcher::method()},
                       {"registerOptions",QJsonObject{{"watchers",watchers}}}};
}

static bool received(const QSignalSpy &spy, const QString &path, int type)
{
    const QString uri = fileUri(path);
    for (const auto &args : spy) {
        for (const QJsonValue &value : args.first().toJsonArray()) {
            const QJsonObject event = value.toObject();
            if (event.value("uri").toString() == uri && event.value("type").toInt() == type) {
                return true;
            }
        }
    }
    return false;
}

class FileWatcherTest : public QObject
{
    Q_OBJECT
private slots:
    void diskEvents();
    void missingRoot();
    void definitionInSiblingModule();
};

void FileWatcherTest::diskEvents()
{
    const QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.path();
    const QString existing = root + "/before.go";
    const QString created = root + "/nested/disk #edit.go";
    const QString work = root + "/go.work";
    const QString ignored = root + "/ignored.txt";
    QVERIFY(writeFile(existing,"package demo\n"));
    QVERIFY(writeFile(work,"go 1.22.0\n"));

    GoplsFileWatcher watcher;
    QSignalSpy events(&watcher,&GoplsFileWatcher::filesChanged);
    watcher.setWorkspaceRoot(root);
    const auto goFiles = registration("go-files",QJsonArray{QJsonObject{{"globPattern","**/*.go"}}});
    const auto workFile = registration("work",QJsonArray{QJsonObject{{"globPattern","**/*.{mod,work}"},{"kind",2}}});
    watcher.registerWatchers(QJsonArray{goFiles,workFile});
    QVERIFY(events.isEmpty());

    QVERIFY(QDir(root).mkdir("nested"));
    QVERIFY(writeFile(created,"package demo\n"));
    QVERIFY(writeFile(ignored,"ignored"));
    QVERIFY(writeFile(existing,"package demo\nvar Updated int\n"));
    QVERIFY(writeFile(work,"go 1.22.0\nuse .\n"));
    QTRY_VERIFY(received(events,created,1));
    QVERIFY(received(events,existing,2));
    QVERIFY(received(events,work,2));
    QVERIFY(!received(events,ignored,1));

    // QSaveFile replaced the watched file. An in-place write only notifies the rearmed file watch.
    events.clear();
    QFile inPlace(existing);
    QVERIFY(inPlace.open(QIODevice::WriteOnly | QIODevice::Append));
    QVERIFY(inPlace.write("var StillWatched int\n") > 0);
    inPlace.close();
    QTRY_VERIFY(received(events,existing,2));

    events.clear();
    QVERIFY(QDir(root + "/nested").removeRecursively());
    QVERIFY(QFile::remove(work));
    QTRY_VERIFY(received(events,created,3));
    QVERIFY(!received(events,work,3));

    watcher.unregisterWatchers(QJsonArray{goFiles});
    events.clear();
    QVERIFY(writeFile(existing,"package demo\nvar AfterUnregister int\n"));
    QTest::qWait(250);
    QVERIFY(events.isEmpty());
}

void FileWatcherTest::missingRoot()
{
    const QTemporaryDir temp;
    QVERIFY(temp.isValid());
    const QString root = temp.path() + "/vendor";
    const QString file = root + "/sub/file.go";
    GoplsFileWatcher watcher;
    QSignalSpy events(&watcher,&GoplsFileWatcher::filesChanged);
    const QJsonObject relative{{"baseUri",fileUri(root)},{"pattern","**/*.go"}};
    watcher.registerWatchers(QJsonArray{registration("vendor",QJsonArray{QJsonObject{{"globPattern",relative}}})});
    for (int i = 0; i < 2; ++i) {
        QVERIFY(QDir().mkpath(root + "/sub"));
        QVERIFY(writeFile(file,"package sub\n"));
        QTRY_VERIFY(received(events,file,1));
        events.clear();
        QVERIFY(QDir(root).removeRecursively());
        QTRY_VERIFY(received(events,file,3));
        events.clear();
    }
    watcher.clear();
    QVERIFY(QDir().mkpath(root + "/sub"));
    QVERIFY(writeFile(file,"package sub\n"));
    QTest::qWait(250);
    QVERIFY(events.isEmpty());
}

void FileWatcherTest::definitionInSiblingModule()
{
    QString gopls = QString::fromLocal8Bit(qgetenv("LITEIDE_TEST_GOPLS"));
    if (gopls.isEmpty()) {
        gopls = QStandardPaths::findExecutable("gopls");
    }
    if (gopls.isEmpty()) {
        QSKIP("gopls required for the integration test (set LITEIDE_TEST_GOPLS)");
    }
    const QTemporaryDir temp;
    QVERIFY(temp.isValid());
    QDir dir(temp.path());
    QVERIFY(dir.mkdir("app"));
    QVERIFY(dir.mkdir("lib"));
    const QString root = dir.canonicalPath();
    QVERIFY(writeFile(root + "/go.work","go 1.22.0\nuse (\n./app\n./lib\n)\n"));
    QVERIFY(writeFile(root + "/app/go.mod","module example.com/app\n\ngo 1.22.0\n"));
    QVERIFY(writeFile(root + "/lib/go.mod","module example.com/lib\n\ngo 1.22.0\n"));
    const QString dependency = root + "/lib/context.go";
    const QByteArray initial = "package lib\n\ntype Context struct{}\n";
    QVERIFY(writeFile(dependency,initial));
    const QString caller = root + "/app/main.go";
    const QByteArray text = "package app\n\nimport \"example.com/lib\"\n\nfunc use(ctx lib.Context) { ctx.RegisterExternalBuiltin() }\n";
    QVERIFY(writeFile(caller,text));

    GoplsClient client;
    QSignalSpy ready(&client,&GoplsClient::initialized);
    QHash<int,QJsonArray> definitions;
    connect(&client,&GoplsClient::response,this,[&](int id, const QString &method, const QJsonValue &result, const QJsonObject &) {
        if (method == "textDocument/definition") {
            definitions.insert(id,result.toArray());
        }
    });
    const QString uri = fileUri(root + "/app");
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.remove("GOWORK");
    QVERIFY(client.start(gopls,root + "/app",env,QJsonObject{{"rootUri",uri},
           {"workspaceFolders",QJsonArray{QJsonObject{{"uri",uri},{"name","app"}}}}}));
    QTRY_COMPARE(ready.size(),1);
    const QJsonObject document{{"uri",fileUri(caller)}};
    client.notify("textDocument/didOpen",QJsonObject{{"textDocument",QJsonObject{{"uri",fileUri(caller)},
                  {"languageId","go"},{"version",1},{"text",QString::fromUtf8(text)}}}});
    const auto definition = [&](int column) {
        return client.request("textDocument/definition",QJsonObject{{"textDocument",document},
                {"position",QJsonObject{{"line",4},{"character",column}}}});
    };
    const int known = definition(17); // Context
    QTRY_VERIFY(definitions.contains(known));
    QCOMPARE(definitions.value(known).size(),1);
    QCOMPARE(definitions.value(known).first().toObject().value("uri").toString(),fileUri(dependency));
    const int missing = definition(35); // RegisterExternalBuiltin
    QTRY_VERIFY(definitions.contains(missing));
    QVERIFY(definitions.value(missing).isEmpty());

    QVERIFY(writeFile(dependency,initial + "\nfunc (Context) RegisterExternalBuiltin() {}\n"));
    QString target;
    for (int attempt = 0; attempt < 20 && target.isEmpty(); ++attempt) {
        QTest::qWait(250);
        const int id = definition(35);
        QTRY_VERIFY(definitions.contains(id));
        const auto locations = definitions.take(id);
        if (!locations.isEmpty()) {
            target = locations.first().toObject().value("uri").toString();
        }
    }
    QCOMPARE(target,fileUri(dependency));
    QCOMPARE(ready.size(),1);
    client.stop();
}

QTEST_GUILESS_MAIN(FileWatcherTest)
#include "tst_gopls_filewatcher.moc"
