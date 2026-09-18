#include "ScenePackageReader.h"

#include <QDataStream>
#include <QFile>

bool ScenePackageReader::open(const QString &packagePath, QString *error)
{
    m_entries.clear();
    m_packagePath.clear();
    m_dataOffset = 0;

    QFile file(packagePath);
    if (!file.open(QIODevice::ReadOnly)) {
        if (error) *error = QStringLiteral("无法打开场景包：%1").arg(file.errorString());
        return false;
    }

    QDataStream stream(&file);
    stream.setByteOrder(QDataStream::LittleEndian);
    quint32 packageVersion = 0;
    quint32 entryCount = 0;
    stream >> packageVersion;
    if (stream.status() != QDataStream::Ok || packageVersion == 0) {
        if (error) *error = QStringLiteral("无效的场景包目录");
        return false;
    }

    const QByteArray magic = file.read(8);
    if (magic != QByteArrayLiteral("PKGV0021")) {
        if (error) *error = QStringLiteral("仅支持 PKGV0021 场景包");
        return false;
    }
    stream >> entryCount;
    if (stream.status() != QDataStream::Ok || entryCount == 0 || entryCount > 100000) {
        if (error) *error = QStringLiteral("场景包条目数量无效");
        return false;
    }

    for (quint32 index = 0; index < entryCount; ++index) {
        quint32 nameLength = 0;
        quint32 offset = 0;
        quint32 size = 0;
        stream >> nameLength;
        if (stream.status() != QDataStream::Ok || nameLength == 0 || nameLength > 32768) {
            if (error) *error = QStringLiteral("场景包文件名损坏");
            return false;
        }
        const QByteArray rawName = file.read(nameLength);
        stream >> offset >> size;
        if (rawName.size() != static_cast<qsizetype>(nameLength)
            || stream.status() != QDataStream::Ok
            || offset > static_cast<quint64>(file.size()) || size > static_cast<quint64>(file.size())) {
            if (error) *error = QStringLiteral("场景包文件索引越界");
            return false;
        }
        m_entries.insert(QString::fromUtf8(rawName), Entry{offset, size});
    }

    m_dataOffset = static_cast<quint32>(file.pos());
    for (auto entry = m_entries.cbegin(); entry != m_entries.cend(); ++entry) {
        if (static_cast<quint64>(m_dataOffset) + entry->offset + entry->size > static_cast<quint64>(file.size())) {
            m_entries.clear();
            if (error) *error = QStringLiteral("场景包资源数据越界");
            return false;
        }
    }
    m_packagePath = packagePath;
    return true;
}

QStringList ScenePackageReader::fileNames() const
{
    return m_entries.keys();
}

QByteArray ScenePackageReader::readFile(const QString &name, QString *error) const
{
    const auto entry = m_entries.constFind(name);
    if (entry == m_entries.cend()) {
        if (error) *error = QStringLiteral("场景包内没有 %1").arg(name);
        return {};
    }
    QFile file(m_packagePath);
    if (!file.open(QIODevice::ReadOnly) || !file.seek(static_cast<qint64>(m_dataOffset) + entry->offset)) {
        if (error) *error = QStringLiteral("无法读取场景资源");
        return {};
    }
    return file.read(entry->size);
}

QByteArray ScenePackageReader::sceneJson(QString *error) const
{
    return readFile(QStringLiteral("scene.json"), error);
}
