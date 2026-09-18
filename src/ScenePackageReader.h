#pragma once

#include <QHash>
#include <QString>

class ScenePackageReader {
public:
    struct Entry {
        quint32 offset = 0;
        quint32 size = 0;
    };

    bool open(const QString &packagePath, QString *error = nullptr);
    QStringList fileNames() const;
    QByteArray readFile(const QString &name, QString *error = nullptr) const;
    QByteArray sceneJson(QString *error = nullptr) const;

private:
    QString m_packagePath;
    quint32 m_dataOffset = 0;
    QHash<QString, Entry> m_entries;
};
