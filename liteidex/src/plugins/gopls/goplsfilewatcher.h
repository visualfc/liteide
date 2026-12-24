#ifndef GOPLSFILEWATCHER_H
#define GOPLSFILEWATCHER_H

#include <QDateTime>
#include <QFileSystemWatcher>
#include <QHash>
#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>

class GoplsFileWatcher : public QObject
{
    Q_OBJECT
public:
    explicit GoplsFileWatcher(QObject *parent = 0);
    void setWorkspaceRoot(const QString &root);
    void registerWatchers(const QJsonArray &registrations);
    void unregisterWatchers(const QJsonArray &unregistrations);
    void clear();

    static const char *method();

signals:
    void filesChanged(const QJsonArray &changes);

private:
    struct Pattern {
        QString directory;
        QRegularExpression expression;
        bool recursive;
        int kind;
        bool matches(const QString &path) const;
        bool operator==(const Pattern &other) const;
    };
    struct Stamp {
        qint64 size;
        QDateTime modified;
        QDateTime metadataChanged;
        bool operator==(const Stamp &other) const;
    };
    struct Directory {
        QHash<QString,Stamp> files;
        QSet<QString> children;
    };

    static QList<Pattern> patterns(const QString &root, const QHash<QString,QJsonArray> &registrations);
    void updatePatterns();
    void flush();
    void refreshRoots();
    void refreshDirectory(const QString &path, bool recursive, bool deep);
    void removeDirectory(const QString &path);
    void refreshFile(Directory &directory, const QString &path);
    void watchPath(const QString &path, QSet<QString> &watched);
    void syncWatches();
    void appendChange(const QString &path, int type, int kind);
    void publishChanges();
    bool isRecursive(const QString &path) const;

    QString m_root;
    QHash<QString,QJsonArray> m_registrations;
    QList<Pattern> m_patterns;
    QList<Pattern> m_previousPatterns;
    QHash<QString,Directory> m_directories;
    QSet<QString> m_anchors;
    QSet<QString> m_watchedFiles;
    QSet<QString> m_watchedDirectories;
    QSet<QString> m_dirtyFiles;
    QSet<QString> m_dirtyDirectories;
    QJsonArray m_changes;
    QFileSystemWatcher m_watcher;
    QTimer m_timer;
    bool m_updatingPatterns = false;
};

#endif // GOPLSFILEWATCHER_H
