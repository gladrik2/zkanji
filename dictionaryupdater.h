/*
** This file is part of zkanji, a free software released under the terms of the
** GNU General Public License version 3. See the file LICENSE for details.
**/

#ifndef DICTIONARYUPDATER_H
#define DICTIONARYUPDATER_H

#include <QJsonObject>
#include <QObject>
#include <QProcess>
#include <QTimer>
#include <memory>

class Dictionary;
class QTemporaryDir;
class QWidget;

class DictionaryUpdater : public QObject
{
    Q_OBJECT
public:
    static DictionaryUpdater* instance();
    ~DictionaryUpdater();

    // Run in the updater process before acquiring the main application's instance lock.
    static int buildUpdate(const QString &directory);
    static QString attribution();
    static void showSources(QWidget *parent);

    void start();
    void checkNow();
    void approvePending();
    void installPending();
    bool stageLocalVocabulary(Dictionary *dictionary);

    QString activeDirectory() const;
    QString userDataPath() const;
    QString vocabularyDate() const;
    QString kanjiDate() const;
    QString radicalDate() const;
    QString lastChecked() const;
    QString status() const;
    bool isChecking() const;
    bool canApprove() const;
    bool needsReview() const;

signals:
    void changed();

private:
    explicit DictionaryUpdater(QObject *parent);

    QString pathFor(const QString &generation) const;
    bool writeState(const QJsonObject &next);
    void removeUnusedGenerations();
    void tick();
    void check(bool scheduled);
    void checkFinished(bool succeeded);
    void reportError(const QString &error);
    QString installedDate(const QString &source) const;

    QString root;
    QJsonObject state;
    QTimer timer;
    QTimer timeout;
    QProcess worker;
    std::unique_ptr<QTemporaryDir> staging;
    QString error;
    bool validState = true;
    bool scheduledCheck = false;
};

#endif // DICTIONARYUPDATER_H
