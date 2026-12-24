#include "goplsfilewatcher.h"

#include <QDirIterator>
#include <QFileInfo>
#include <QJsonObject>
#include <QUrl>
#include <algorithm>

// LSP globs use '/' as the separator and **/ also matches zero directories.
static QString globExpression(const QString &glob)
{
    QString expression = "\\A";
    int alternatives = 0;
    for (int i = 0; i < glob.size(); ++i) {
        const QChar c = glob.at(i);
        if (c == '*') {
            if (i + 1 < glob.size() && glob.at(i + 1) == '*') {
                ++i;
                if (i + 1 < glob.size() && glob.at(i + 1) == '/') {
                    ++i;
                    expression += "(?:.*/)?";
                } else {
                    expression += ".*";
                }
            } else {
                expression += "[^/]*";
            }
        } else if (c == '?') {
            expression += "[^/]";
        } else if (c == '{') {
            ++alternatives;
            expression += "(?:";
        } else if (c == '}' && alternatives) {
            --alternatives;
            expression += ')';
        } else if (c == ',' && alternatives) {
            expression += '|';
        } else if (c == '[') {
            const int end = glob.indexOf(']',i + 1);
            if (end > i + 1) {
                QString characterClass = glob.mid(i + 1,end - i - 1);
                if (characterClass.startsWith('!')) {
                    characterClass[0] = '^';
                }
                expression += "(?!/)[" + characterClass + "]";
                i = end;
            } else {
                expression += "\\[";
            }
        } else {
            expression += QRegularExpression::escape(QString(c));
        }
    }
    return expression + "\\z";
}

GoplsFileWatcher::GoplsFileWatcher(QObject *parent) : QObject(parent)
{
    m_timer.setSingleShot(true);
    m_timer.setInterval(50);
    connect(&m_timer,&QTimer::timeout,this,&GoplsFileWatcher::flush);
    connect(&m_watcher,&QFileSystemWatcher::fileChanged,this,[this](const QString &path) {
        m_dirtyFiles.insert(path);
        if (!m_timer.isActive()) {
            m_timer.start();
        }
    });
    connect(&m_watcher,&QFileSystemWatcher::directoryChanged,this,[this](const QString &path) {
        m_dirtyDirectories.insert(path);
        if (!m_timer.isActive()) {
            m_timer.start();
        }
    });
}

const char *GoplsFileWatcher::method()
{
    return "workspace/didChangeWatchedFiles";
}

void GoplsFileWatcher::setWorkspaceRoot(const QString &root)
{
    if (root != m_root) {
        m_root = root;
        updatePatterns();
    }
}

void GoplsFileWatcher::registerWatchers(const QJsonArray &registrations)
{
    bool changed = false;
    for (const QJsonValue &value : registrations) {
        const QJsonObject registration = value.toObject();
        if (registration.value("method").toString() == method()) {
            changed = true;
            m_registrations.insert(registration.value("id").toString(),
                                   registration.value("registerOptions").toObject().value("watchers").toArray());
        }
    }
    if (changed) {
        updatePatterns();
    }
}

void GoplsFileWatcher::unregisterWatchers(const QJsonArray &unregistrations)
{
    bool changed = false;
    for (const QJsonValue &value : unregistrations) {
        const QJsonObject registration = value.toObject();
        if (registration.value("method").toString() == method()) {
            changed |= m_registrations.remove(registration.value("id").toString()) != 0;
        }
    }
    if (changed) {
        updatePatterns();
    }
}

void GoplsFileWatcher::clear()
{
    m_timer.stop();
    m_root.clear();
    m_registrations.clear();
    m_patterns.clear();
    m_previousPatterns.clear();
    m_directories.clear();
    m_anchors.clear();
    m_dirtyFiles.clear();
    m_dirtyDirectories.clear();
    m_changes = QJsonArray();
    const QStringList files = m_watcher.files();
    const QStringList directories = m_watcher.directories();
    if (!files.isEmpty()) {
        m_watcher.removePaths(files);
    }
    if (!directories.isEmpty()) {
        m_watcher.removePaths(directories);
    }
    m_watchedFiles.clear();
    m_watchedDirectories.clear();
}

bool GoplsFileWatcher::Pattern::matches(const QString &path) const
{
    const QString prefix = directory.endsWith('/') ? directory : directory + '/';
    return path.startsWith(prefix) && expression.match(path.mid(prefix.size())).hasMatch();
}

bool GoplsFileWatcher::Pattern::operator==(const Pattern &other) const
{
    return directory == other.directory && expression == other.expression && kind == other.kind;
}

bool GoplsFileWatcher::Stamp::operator==(const Stamp &other) const
{
    return size == other.size && modified == other.modified && metadataChanged == other.metadataChanged;
}

QList<GoplsFileWatcher::Pattern> GoplsFileWatcher::patterns(const QString &root, const QHash<QString,QJsonArray> &registrations)
{
    QList<Pattern> result;
    for (const QJsonArray &watchers : registrations) {
        for (const QJsonValue &value : watchers) {
            const QJsonObject watcher = value.toObject();
            const QJsonValue glob = watcher.value("globPattern");
            QString directory = root;
            QString pattern = glob.toString();
            if (glob.isObject()) {
                const QJsonObject relative = glob.toObject();
                const QJsonValue base = relative.value("baseUri");
                directory = QUrl(base.isObject() ? base.toObject().value("uri").toString() : base.toString()).toLocalFile();
                pattern = relative.value("pattern").toString();
                if (directory.isEmpty()) {
                    continue;
                }
            }
            if (pattern.isEmpty()) {
                continue;
            }
            const int wildcard = pattern.indexOf(QRegularExpression("[*?\\[{]"));
            const int slash = pattern.left(wildcard < 0 ? pattern.size() : wildcard).lastIndexOf('/');
            if (slash >= 0) {
                const QString prefix = pattern.left(slash + 1);
                if (QDir::isAbsolutePath(prefix)) {
                    directory = prefix;
                } else if (!directory.isEmpty()) {
                    directory = QDir(directory).filePath(prefix);
                }
                pattern = pattern.mid(slash + 1);
            }
            const int kind = watcher.value("kind").toInt(7);
            const QRegularExpression expression(globExpression(pattern),QRegularExpression::DotMatchesEverythingOption);
            if (!directory.isEmpty() && kind && expression.isValid()) {
                const Pattern entry{QDir::cleanPath(directory),expression,pattern.contains('/') || pattern.contains("**"),kind};
                if (!result.contains(entry)) {
                    result.append(entry);
                }
            }
        }
    }
    return result;
}

static bool containsPath(const QString &directory, const QString &path)
{
    return path == directory || path.startsWith(directory.endsWith('/') ? directory : directory + '/');
}

bool GoplsFileWatcher::isRecursive(const QString &path) const
{
    return std::any_of(m_patterns.cbegin(),m_patterns.cend(),[&path](const Pattern &p) {
        return p.recursive && containsPath(p.directory,path);
    });
}

void GoplsFileWatcher::watchPath(const QString &path, QSet<QString> &watched)
{
    if (!watched.contains(path) && m_watcher.addPath(path)) {
        watched.insert(path);
    }
}

void GoplsFileWatcher::syncWatches()
{
    const QStringList files = m_watcher.files();
    const QStringList directories = m_watcher.directories();
    m_watchedFiles = QSet<QString>(files.begin(),files.end());
    m_watchedDirectories = QSet<QString>(directories.begin(),directories.end());
}

void GoplsFileWatcher::appendChange(const QString &path, int type, int kind)
{
    if (m_updatingPatterns && !std::any_of(m_previousPatterns.cbegin(),m_previousPatterns.cend(),[&path](const Pattern &p) { return p.matches(path); })) {
        return;
    }
    if (std::any_of(m_patterns.cbegin(),m_patterns.cend(),[&path,kind](const Pattern &p) { return (p.kind & kind) && p.matches(path); })) {
        m_changes.append(QJsonObject{{"uri",QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded)},{"type",type}});
    }
}

void GoplsFileWatcher::refreshFile(Directory &directory, const QString &path)
{
    const bool signaled = m_dirtyFiles.remove(path);
    const bool matched = std::any_of(m_patterns.cbegin(),m_patterns.cend(),[&path](const Pattern &p) { return p.matches(path); });
    auto old = directory.files.find(path);
    const QFileInfo info(path);
    if (!matched || !info.isFile()) {
        if (old != directory.files.end()) {
            directory.files.erase(old);
            appendChange(path,3,4);
        }
        if (m_watchedFiles.remove(path)) {
            m_watcher.removePath(path);
        }
        return;
    }
    const bool rearm = old != directory.files.end() && !m_watchedFiles.contains(path);
    watchPath(path,m_watchedFiles);
#if QT_VERSION >= QT_VERSION_CHECK(5, 10, 0)
    const QDateTime metadataChanged = info.metadataChangeTime();
#else
    const QDateTime metadataChanged;
#endif
    const Stamp stamp{info.size(),info.lastModified(),metadataChanged};
    if (old == directory.files.end()) {
        directory.files.insert(path,stamp);
        appendChange(path,1,1);
    } else if (signaled || (rearm && m_watchedFiles.contains(path)) || !(old.value() == stamp)) {
        old.value() = stamp;
        appendChange(path,2,2);
    }
}

void GoplsFileWatcher::removeDirectory(const QString &path)
{
    const Directory previous = m_directories.take(path);
    for (const QString &file : previous.files.keys()) {
        m_dirtyFiles.remove(file);
        if (m_watchedFiles.remove(file)) {
            m_watcher.removePath(file);
        }
        appendChange(file,3,4);
    }
    if (m_watchedDirectories.remove(path)) {
        m_watcher.removePath(path);
    }
}

void GoplsFileWatcher::refreshDirectory(const QString &path, bool recursive, bool deep)
{
    if (!QFileInfo(path).isDir()) {
        for (const QString &directory : m_directories.keys()) {
            if (containsPath(path,directory)) {
                removeDirectory(directory);
            }
        }
        return;
    }

    // Install the watch before listing entries, so changes during discovery queue another event.
    deep = deep || !m_watchedDirectories.contains(path);
    watchPath(path,m_watchedDirectories);
    Directory &state = m_directories[path];
    QSet<QString> remainingFiles;
    for (auto it = state.files.cbegin(); it != state.files.cend(); ++it) {
        remainingFiles.insert(it.key());
    }
    QSet<QString> children;
    const auto filters = QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot | (recursive ? QDir::Dirs : QDir::Filters());
    QDirIterator entries(path,filters);
    while (entries.hasNext()) {
        const QString entry = entries.next();
        const QFileInfo info = entries.fileInfo();
        if (info.isDir()) {
            const QString name = info.fileName();
            if (!info.isSymLink() && name != ".git" && name != ".hg" && name != ".svn") {
                children.insert(entry);
            }
        } else if (info.isFile()) {
            remainingFiles.remove(entry);
            refreshFile(state,entry);
        }
    }
    for (const QString &file : remainingFiles) {
        refreshFile(state,file);
    }
    const QSet<QString> removed = state.children - children;
    state.children = children;
    for (const QString &child : removed) {
        if (!QFileInfo(child).isDir()) {
            refreshDirectory(child,false,false);
        }
    }
    for (const QString &child : children) {
        if (deep || !m_directories.contains(child) || !m_watchedDirectories.contains(child)) {
            refreshDirectory(child,true,deep);
        }
    }
}

void GoplsFileWatcher::refreshRoots()
{
    QSet<QString> anchors;
    QSet<QString> roots;
    for (const Pattern &pattern : m_patterns) {
        roots.insert(pattern.directory);
    }
    for (const QString &root : roots) {
        if (!m_directories.contains(root) || m_updatingPatterns) {
            refreshDirectory(root,isRecursive(root),m_updatingPatterns);
        }
        // A missing root (e.g. vendor) is discovered when its closest existing parent changes.
        if (!m_directories.contains(root)) {
            QString path = root;
            while (!QFileInfo(path).isDir()) {
                const QString parent = QFileInfo(path).absolutePath();
                if (parent == path) {
                    break;
                }
                path = parent;
            }
            watchPath(path,m_watchedDirectories);
            anchors.insert(path);
        }
    }
    for (const QString &anchor : m_anchors - anchors) {
        if (!m_directories.contains(anchor) && m_watchedDirectories.remove(anchor)) {
            m_watcher.removePath(anchor);
        }
    }
    m_anchors = anchors;
}

void GoplsFileWatcher::updatePatterns()
{
    const QList<Pattern> next = patterns(m_root,m_registrations);
    if (m_patterns.size() == next.size() && std::is_permutation(m_patterns.cbegin(),m_patterns.cend(),next.cbegin())) {
        return;
    }
    m_previousPatterns = m_patterns;
    m_patterns = next;
    m_updatingPatterns = true;
    QSet<QString> roots;
    for (const Pattern &pattern : m_patterns) {
        roots.insert(pattern.directory);
    }
    for (const QString &directory : m_directories.keys()) {
        if (!roots.contains(directory) && !isRecursive(directory)) {
            removeDirectory(directory);
        }
    }
    flush();
}

void GoplsFileWatcher::flush()
{
    m_timer.stop();
    syncWatches(); // Qt drops watches when a path is removed or atomically replaced.
    const QSet<QString> directories = m_dirtyDirectories;
    m_dirtyDirectories.clear();
    for (const QString &path : directories) {
        if (m_directories.contains(path)) {
            refreshDirectory(path,isRecursive(path),false);
        }
    }
    refreshRoots();
    const QSet<QString> files = m_dirtyFiles;
    for (const QString &path : files) {
        auto directory = m_directories.find(QFileInfo(path).absolutePath());
        if (directory != m_directories.end()) {
            refreshFile(directory.value(),path);
        }
    }
    m_dirtyFiles.clear();
    publishChanges();
}

void GoplsFileWatcher::publishChanges()
{
    m_updatingPatterns = false;
    m_previousPatterns.clear();
    if (!m_changes.isEmpty()) {
        const QJsonArray changes = m_changes;
        m_changes = QJsonArray();
        emit filesChanged(changes);
    }
}
