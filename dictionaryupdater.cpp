/*
** This file is part of zkanji, a free software released under the terms of the
** GNU General Public License version 3. See the file LICENSE for details.
**/

#include "dictionaryupdater.h"

#include <QApplication>
#include <QCryptographicHash>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QEventLoop>
#include <QFile>
#include <QJsonDocument>
#include <QLocale>
#include <QMessageBox>
#include <QNetworkAccessManager>
#include <QNetworkProxyFactory>
#include <QNetworkReply>
#include <QPushButton>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QTextBrowser>
#include <QVBoxLayout>
#include <QtEndian>

#include <algorithm>
#include <iterator>
#include <zlib.h>

#include "datasettings.h"
#include "globalui.h"
#include "import.h"
#include "importreplaceform.h"
#include "kanji.h"
#include "worddeck.h"
#include "words.h"
#include "zkanjiform.h"
#include "zkanjimain.h"

namespace
{
    const char *const sourceNames[] = { "JMdict_e", "kanjidic", "radkfile" };
    const char *const upstream = "https://www.edrdg.org/pub/Nihongo/";
    const char *const vocabularyFile = "/English.zkj";
    const char *const baseFile = "/zdict.zkj";
    const char *const userFile = "/English.zkuser";
    const int importVersion = 1;

    QJsonObject readJson(const QString &path)
    {
        QFile file(path);
        if (!file.open(QIODevice::ReadOnly))
            return {};
        return QJsonDocument::fromJson(file.read(64 * 1024)).object();
    }

    bool writeJson(const QString &path, const QJsonObject &object)
    {
        QSaveFile file(path);
        const QByteArray data = QJsonDocument(object).toJson(QJsonDocument::Compact);
        return file.open(QIODevice::WriteOnly) && file.write(data) == data.size() && file.commit();
    }

    QString fileHash(const QString &path)
    {
        QFile file(path);
        QCryptographicHash hash(QCryptographicHash::Sha256);
        if (!file.open(QIODevice::ReadOnly) || !hash.addData(&file))
            return {};
        return QString::fromLatin1(hash.result().toHex());
    }

    QJsonObject manifest(const QString &directory)
    {
        return directory.isEmpty() ? QJsonObject() : readJson(directory + "/sources.json");
    }

    bool writeManifest(const QString &directory, const QJsonObject &sources)
    {
        const QString wordsHash = fileHash(directory + vocabularyFile);
        const QString baseHash = fileHash(directory + baseFile);
        return !wordsHash.isEmpty() && !baseHash.isEmpty() && writeJson(directory + "/sources.json", {
            { "version", importVersion }, { "sources", sources }, { "wordsHash", wordsHash }, { "baseHash", baseHash }
        });
    }

    bool validGenerationName(const QString &name)
    {
        static const QRegularExpression pattern(QStringLiteral("^generation-[a-zA-Z0-9]{6}$"));
        return pattern.match(name).hasMatch();
    }

    QDateTime readTime(const QJsonObject &object, const char *key)
    {
        return QDateTime::fromString(object.value(key).toString(), Qt::ISODate);
    }

    QString formatDate(QDate date)
    {
        return QLocale().toString(date, QLocale::ShortFormat);
    }

    // The importer stores the kanji and radicals globally. Hold the old base in memory
    // until the dictionary and its migrated study data have both been committed.
    struct PreviousBase
    {
        PreviousBase() { swap(); }
        ~PreviousBase() { if (!committed) swap(); }

        void swap()
        {
            std::swap(kanji, ZKanji::kanjis);
            std::swap(validKanji, ZKanji::validkanji);
            std::swap(parts, ZKanji::radklist);
            std::swap(counts, ZKanji::radkcnt);
            radicals.swap(ZKanji::radlist);
            commons.swap(ZKanji::commons);
        }

        bool compatible() const
        {
            if (kanji.size() != ZKanji::kanjis.size() || parts.size() != ZKanji::radklist.size())
                return false;

            for (size_t ix = 0; ix < kanji.size(); ++ix)
                if (kanji[ix]->ch != ZKanji::kanjis[ix]->ch)
                    return false;

            for (size_t ix = 0; ix < parts.size(); ++ix)
                if (parts[ix].first != ZKanji::radklist[ix].first)
                    return false;

            return true;
        }

        smartvector<KanjiEntry> kanji;
        std::vector<uchar> validKanji;
        std::vector<std::pair<ushort, fastarray<ushort>>> parts;
        std::vector<uchar> counts;
        KanjiRadicalList radicals;
        WordCommonsTree commons;
        bool committed = false;
    };

    struct Download
    {
        QByteArray data;
        QString etag;
        QDateTime modified;
        QString error;
    };

    Download requestSource(QNetworkAccessManager &network, const QString &name, bool headersOnly)
    {
        QNetworkRequest request(QUrl(QString::fromLatin1(upstream) + name + ".gz"));
        request.setRawHeader("User-Agent", "zkanji dictionary updater");
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::SameOriginRedirectPolicy);
        std::unique_ptr<QNetworkReply> reply(headersOnly ? network.head(request) : network.get(request));

        Download download;
        constexpr int maxCompressedBytes = 32 * 1024 * 1024;
        auto receive = [&] {
            if (reply->bytesAvailable() <= maxCompressedBytes - download.data.size())
                download.data += reply->readAll();
            else
            {
                download.error = DictionaryUpdater::tr("The download is larger than expected.");
                reply->abort();
            }
        };

        QEventLoop loop;
        QTimer deadline;
        deadline.setSingleShot(true);
        QObject::connect(reply.get(), &QNetworkReply::readyRead, &loop, receive);
        QObject::connect(reply.get(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QObject::connect(&deadline, &QTimer::timeout, &loop, [&] {
            download.error = DictionaryUpdater::tr("The connection timed out.");
            reply->abort();
        });
        deadline.start(headersOnly ? 15000 : 120000);
        if (!reply->isFinished())
            loop.exec();

        if (download.error.isEmpty())
        {
            if (reply->error() != QNetworkReply::NoError)
                download.error = reply->errorString();
            else if (reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() != 200)
                download.error = DictionaryUpdater::tr("EDRDG returned an unexpected response.");
            else if (!headersOnly)
                receive();
        }
        download.etag = QString::fromLatin1(reply->rawHeader("ETag"));
        download.modified = reply->header(QNetworkRequest::LastModifiedHeader).toDateTime().toUTC();
        return download;
    }

    // zlib checks the gzip trailer, including the CRC of the unpacked data.
    bool unpackSource(const QByteArray &compressed, const QString &path, QString &checksum)
    {
        z_stream stream = {};
        if (inflateInit2(&stream, MAX_WBITS + 16) != Z_OK)
            return false;

        QFile file(path);
        QCryptographicHash hash(QCryptographicHash::Sha256);
        constexpr int maxUncompressedBytes = 128 * 1024 * 1024;
        char buffer[64 * 1024];
        int result = Z_DATA_ERROR;
        if (file.open(QIODevice::WriteOnly))
        {
            stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(compressed.constData()));
            stream.avail_in = compressed.size();
            do
            {
                stream.next_out = reinterpret_cast<Bytef*>(buffer);
                stream.avail_out = sizeof(buffer);
                result = inflate(&stream, Z_NO_FLUSH);
                const int bytes = sizeof(buffer) - stream.avail_out;
                if (stream.total_out > maxUncompressedBytes || file.write(buffer, bytes) != bytes)
                {
                    result = Z_DATA_ERROR;
                    break;
                }
                hash.addData(buffer, bytes);
            } while (result == Z_OK);
        }

        const bool complete = result == Z_STREAM_END && stream.avail_in == 0 && stream.total_out > 0 && file.flush();
        inflateEnd(&stream);
        if (complete)
            checksum = QString::fromLatin1(hash.result().toHex());
        return complete;
    }

    QDate upstreamDate(const QString &name, const Download &download, const QString &path)
    {
        // JMdict and KANJIDIC have an embedded release date. The gzip timestamp is
        // more informative for RADKFILE because the server republishes that file daily.
        if (name != "radkfile")
        {
            QFile file(path);
            if (file.open(QIODevice::ReadOnly))
            {
                const QRegularExpression pattern(name == "JMdict_e" ?
                    QStringLiteral("<!-- JMdict created: (\\d{4}-\\d{2}-\\d{2}) -->") :
                    QStringLiteral("/(\\d{4}-\\d{2}-\\d{2})/"));
                const QString header = QString::fromLatin1(name == "JMdict_e" ? file.read(65536) : file.readLine(4096));
                const QDate date = QDate::fromString(pattern.match(header).captured(1), Qt::ISODate);
                if (date.isValid())
                    return date;
            }
        }

        if (download.data.size() >= 10)
        {
            const quint32 timestamp = qFromLittleEndian<quint32>(download.data.constData() + 4);
            if (timestamp != 0)
                return QDateTime::fromSecsSinceEpoch(timestamp, Qt::UTC).date();
        }
        return download.modified.date();
    }

    bool headerMatches(const Download &download, const QJsonObject &previous)
    {
        if (!download.error.isEmpty())
            return false;
        if (!download.etag.isEmpty())
            return download.etag == previous.value("etag").toString();
        return download.modified.isValid() && download.modified == readTime(previous, "modified");
    }

    int buildSnapshot(const QString &directory)
    {
        auto fail = [&](const QString &error) {
            writeJson(directory + "/result.json", { { "error", error } });
            return 1;
        };

        QNetworkProxyFactory::setUseSystemConfiguration(true);
        QNetworkAccessManager network;
        const QJsonObject previous = readJson(directory + "/previous.json");
        const QJsonObject oldSources = previous.value("version").toInt() == importVersion ?
            previous.value("sources").toObject() : QJsonObject();

        if (!oldSources.isEmpty() && std::all_of(std::begin(sourceNames), std::end(sourceNames), [&](const char *name) {
            return headerMatches(requestSource(network, QString::fromLatin1(name), true), oldSources.value(name).toObject());
        }))
            return writeJson(directory + "/result.json", { { "unchanged", true } }) ? 0 : 1;

        QTemporaryDir inputs(directory + "/inputs-XXXXXX");
        if (!inputs.isValid())
            return fail(DictionaryUpdater::tr("Could not create the import folder."));

        QJsonObject sources;
        bool unchanged = !oldSources.isEmpty();
        for (const char *source : sourceNames)
        {
            const QString name = QString::fromLatin1(source);
            const Download download = requestSource(network, name, false);
            if (!download.error.isEmpty())
                return fail(DictionaryUpdater::tr("Could not download %1. %2").arg(name, download.error));

            const QString path = inputs.path() + '/' + name;
            QString checksum;
            if (!unpackSource(download.data, path, checksum))
                return fail(DictionaryUpdater::tr("The %1 download could not be unpacked or failed validation.").arg(name));

            unchanged = unchanged && checksum == oldSources.value(name).toObject().value("sha256").toString();
            sources.insert(name, QJsonObject {
                { "etag", download.etag }, { "modified", download.modified.toString(Qt::ISODate) },
                { "date", upstreamDate(name, download, path).toString(Qt::ISODate) }, { "sha256", checksum }
            });
        }

        if (unchanged)
        {
            return writeJson(directory + "/result.json", { { "unchanged", true } }) ? 0 : 1;
        }

        for (const QString &name : { QStringLiteral("kanjiorder.txt"), QStringLiteral("radkelement.txt"),
            QStringLiteral("zradfile.txt"), QStringLiteral("JLPTNData.txt") })
        {
            if (!QFile::copy(":/dictionary-import/" + name, inputs.path() + '/' + name))
                return fail(DictionaryUpdater::tr("Could not prepare %1 for import.").arg(name));
        }

        ZKanji::generateValidUnicode();
        DictImport importer;
        std::unique_ptr<Dictionary> dictionary(importer.importDictionaryUpdate(inputs.path()));
        if (!dictionary)
            return fail(DictionaryUpdater::tr("The dictionary import failed. %1").arg(importer.importError()).trimmed());

        // Reject partial or incompatible data even when the importer can read individual entries.
        if (dictionary->entryCount() < 200000 || ZKanji::radklist.size() < 200 ||
            dictionary->findKanjiKanaWord(QStringLiteral("日本"), QStringLiteral("にほん")) == -1 ||
            dictionary->findKanjiKanaWord(QStringLiteral("猫"), QStringLiteral("ねこ")) == -1 ||
            dictionary->findKanjiKanaWord(QStringLiteral("食べる"), QStringLiteral("たべる")) == -1)
            return fail(DictionaryUpdater::tr("The imported dictionary did not pass its entry and lookup checks."));

        if (!dictionary->saveBase(directory + baseFile) || !dictionary->save(directory + vocabularyFile) ||
            !writeManifest(directory, sources))
            return fail(DictionaryUpdater::tr("Could not save the validated dictionary files."));

        return 0;
    }
}

DictionaryUpdater* DictionaryUpdater::instance()
{
    static auto *updater = new DictionaryUpdater(qApp);
    return updater;
}

DictionaryUpdater::DictionaryUpdater(QObject *parent) : QObject(parent), root(ZKanji::userFolder() + "/data/dictionary-updates")
{
    const QString path = root + "/state.json";
    if (QFile::exists(path))
    {
        state = readJson(path);
        validState = state.value("version").toInt() == 1;
        for (const char *key : { "active", "pending", "previous" })
        {
            const QString name = state.value(key).toString();
            validState = validState && (name.isEmpty() || validGenerationName(name));
        }
        if (!validState)
            return;
        error = state.value("error").toString();
        removeUnusedGenerations();
    }

    timer.setInterval(60 * 1000);
    connect(&timer, &QTimer::timeout, this, &DictionaryUpdater::tick);
    timeout.setSingleShot(true);
    connect(&timeout, &QTimer::timeout, this, [this] { worker.kill(); });
    connect(&worker, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
        [this](int code, QProcess::ExitStatus status) { checkFinished(status == QProcess::NormalExit && code == 0); });
    connect(&worker, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            checkFinished(false);
    });
}

DictionaryUpdater::~DictionaryUpdater()
{
    worker.disconnect(this);
    if (worker.state() != QProcess::NotRunning)
    {
        worker.kill();
        worker.waitForFinished(1000);
    }
}

int DictionaryUpdater::buildUpdate(const QString &directory)
{
    try
    {
        return buildSnapshot(directory);
    }
    catch (...)
    {
        writeJson(directory + "/result.json", { { "error", tr("An error occurred while importing the dictionary.") } });
        return 1;
    }
}

QString DictionaryUpdater::pathFor(const QString &generation) const
{
    return validGenerationName(generation) ? root + '/' + generation : QString();
}

QString DictionaryUpdater::activeDirectory() const
{
    return pathFor(state.value("active").toString());
}

QString DictionaryUpdater::userDataPath() const
{
    const QString active = activeDirectory();
    return (active.isEmpty() ? ZKanji::userFolder() + "/data" : active) + userFile;
}

bool DictionaryUpdater::writeState(const QJsonObject &next)
{
    QJsonObject updated = next;
    updated.insert("version", 1);
    if (!validState || !writeJson(root + "/state.json", updated))
        return false;
    state = updated;
    return true;
}

void DictionaryUpdater::removeUnusedGenerations()
{
    const QDir directory(root);
    for (const QString &name : directory.entryList({ "generation-*" }, QDir::Dirs | QDir::NoSymLinks))
    {
        if (validGenerationName(name) && name != state.value("active").toString() &&
            name != state.value("pending").toString() && name != state.value("previous").toString())
            QDir(directory.filePath(name)).removeRecursively();
    }
}

void DictionaryUpdater::start()
{
    if (!validState)
        return;
    timer.start();
    QTimer::singleShot(5000, this, &DictionaryUpdater::tick);
    connect(qApp, &QGuiApplication::applicationStateChanged, this, [this](Qt::ApplicationState appState) {
        if (appState == Qt::ApplicationActive && state.value("offer").toBool())
            QTimer::singleShot(0, this, &DictionaryUpdater::tick);
    });
}

void DictionaryUpdater::tick()
{
    const auto mode = Settings::data.dictionaryUpdateMode;
    if (state.value("offer").toBool() && canApprove() && mode == DictionaryUpdateMode::Ask &&
        qApp->applicationState() == Qt::ApplicationActive && !QApplication::activeModalWidget() &&
        gUI->mainForm() && gUI->mainForm()->isVisible())
    {
        QJsonObject next = state;
        next.remove("offer");
        if (!writeState(next))
        {
            reportError(tr("Could not save the dictionary update status."));
            return;
        }
        QMessageBox prompt(QMessageBox::Question, tr("Dictionary update"),
            tr("A dictionary update from EDRDG is ready. Install it the next time zkanji opens?"),
            QMessageBox::NoButton, gUI->mainForm());
        QPushButton *install = prompt.addButton(tr("Install on next launch"), QMessageBox::AcceptRole);
        QPushButton *later = prompt.addButton(tr("Later"), QMessageBox::RejectRole);
        prompt.setDefaultButton(later);
        prompt.exec();
        if (prompt.clickedButton() == install)
            approvePending();
    }

    if (isChecking() || mode == DictionaryUpdateMode::Manual || state.value("approved").toBool())
        return;

    const QDateTime now = QDateTime::currentDateTimeUtc();
    const QDateTime attempt = readTime(state, "lastAttempt");
    if (attempt.isValid() && attempt <= now && attempt.addDays(1) > now)
        return;

    const QDateTime last = readTime(state, "lastChecked");
    QDateTime due;
    switch (Settings::data.dictionaryUpdateFrequency)
    {
        case DictionaryUpdateFrequency::Daily: due = last.addDays(1); break;
        case DictionaryUpdateFrequency::Weekly: due = last.addDays(7); break;
        case DictionaryUpdateFrequency::Monthly: due = last.addMonths(1); break;
    }
    if (!last.isValid() || last > now || due <= now)
        check(true);
}

void DictionaryUpdater::checkNow()
{
    check(false);
}

void DictionaryUpdater::check(bool scheduled)
{
    if (!validState || isChecking())
        return;
    if (!QDir().mkpath(root))
    {
        reportError(tr("Could not create the dictionary update folder in your user data."));
        return;
    }

    QJsonObject next = state;
    next.insert("lastAttempt", QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    if (!writeState(next))
    {
        reportError(tr("Could not save the dictionary update status."));
        return;
    }

    staging.reset(new QTemporaryDir(root + "/generation-XXXXXX"));
    if (!staging->isValid())
    {
        staging.reset();
        reportError(tr("Could not create a temporary folder for the dictionary update."));
        return;
    }

    const QString pending = pathFor(state.value("pending").toString());
    const auto previous = manifest(pending.isEmpty() ? activeDirectory() : pending);
    if (!previous.isEmpty() && !writeJson(staging->path() + "/previous.json", previous))
    {
        staging.reset();
        reportError(tr("Could not save the previous dictionary's source information."));
        return;
    }

    scheduledCheck = scheduled;
    timeout.start(10 * 60 * 1000);
    worker.start(qApp->applicationFilePath(), { "--build-dictionary-update", staging->path() });
    emit changed();
}

void DictionaryUpdater::checkFinished(bool succeeded)
{
    timeout.stop();
    if (!staging)
        return;

    const QString directory = staging->path();
    const QJsonObject result = readJson(directory + "/result.json");
    const bool unchanged = result.value("unchanged").toBool();
    if (!succeeded || (!unchanged && manifest(directory).isEmpty()))
    {
        staging.reset();
        reportError(result.value("error").toString(tr("Dictionary download or validation did not finish.")));
        return;
    }

    QJsonObject next = state;
    next.insert("lastChecked", QDateTime::currentDateTimeUtc().toString(Qt::ISODate));
    next.remove("error");
    if (!unchanged)
    {
        next.insert("pending", QFileInfo(directory).fileName());
        next.remove("approved");
        next.remove("review");
        next.insert("offer", scheduledCheck && Settings::data.dictionaryUpdateMode == DictionaryUpdateMode::Ask);
    }
    if (!writeState(next))
    {
        staging.reset();
        reportError(tr("Could not save the dictionary update status."));
        return;
    }

    if (!unchanged)
    {
        QFile::remove(directory + "/previous.json");
        staging->setAutoRemove(false);
    }
    staging.reset();
    removeUnusedGenerations();
    error.clear();
    emit changed();
    QTimer::singleShot(0, this, &DictionaryUpdater::tick);
}

void DictionaryUpdater::approvePending()
{
    if (!canApprove())
        return;
    QJsonObject next = state;
    next.insert("approved", true);
    next.remove("error");
    next.remove("offer");
    if (!writeState(next))
    {
        reportError(tr("Could not save the choice to install the dictionary update."));
        return;
    }
    error.clear();
    emit changed();
}

void DictionaryUpdater::installPending()
{
    const QString directory = pathFor(state.value("pending").toString());
    const bool approved = state.value("approved").toBool();
    if (!validState || directory.isEmpty() || (!approved && (needsReview() ||
        Settings::data.dictionaryUpdateMode != DictionaryUpdateMode::Automatic)))
        return;

    const QJsonObject sources = manifest(directory);
    const QString wordsHash = sources.value("wordsHash").toString();
    const QString baseHash = sources.value("baseHash").toString();
    if (wordsHash.isEmpty() || baseHash.isEmpty() || wordsHash != fileHash(directory + vocabularyFile) ||
        baseHash != fileHash(directory + baseFile))
    {
        QJsonObject next = state;
        next.remove("pending");
        next.remove("approved");
        next.remove("review");
        next.remove("offer");
        if (writeState(next))
            removeUnusedGenerations();
        reportError(tr("The downloaded dictionary failed its integrity check. Check for updates again."));
        return;
    }

    try
    {
        PreviousBase previous;
        Dictionary *current = ZKanji::dictionary(0);
        std::unique_ptr<Dictionary> updated(new Dictionary);
        updated->loadBaseFile(directory + baseFile);
        if (!previous.compatible())
            throw tr("The update changes kanji or radical indexes used by your study data.");
        updated->loadFile(directory + vocabularyFile, true, true);

        OriginalWordsList originals;
        std::map<int, int> changes;
        ImportReplaceForm::prepareUpdate(current, updated.get(), originals, changes);
        const bool needsReplacements = std::any_of(changes.begin(), changes.end(),
            [](const std::pair<const int, int> &change) { return change.second == -1; });
        if (needsReplacements)
        {
            QMessageBox prompt(QMessageBox::Question, tr("Review dictionary update"),
                tr("Some saved words need replacements in the new dictionary. Review them before installing the update."));
            QPushButton *review = prompt.addButton(tr("Review words"), QMessageBox::AcceptRole);
            QPushButton *later = prompt.addButton(tr("Later"), QMessageBox::RejectRole);
            prompt.setDefaultButton(later);
            prompt.exec();

            ImportReplaceForm replacement(current, updated.get());
            if (prompt.clickedButton() != review || !replacement.reviewUpdate(changes))
            {
                QJsonObject next = state;
                next.insert("review", true);
                next.remove("approved");
                if (!writeState(next))
                    throw tr("Could not save the pending dictionary update.");
                return;
            }
        }

        updated->copyUserDataForUpdate(current, changes);
        auto *decks = updated->wordDecks();
        for (int ix = 0; ix < tosigned(decks->size()); ++ix)
            decks->items(ix)->remapKanjiReadings(previous.kanji);

        if (!updated->saveUserData(directory + userFile, &originals))
            throw tr("Could not save the migrated dictionary study data.");

        // Commit the pointer only after the complete replacement can be opened on restart.
        QJsonObject next = state;
        next.insert("previous", state.value("active").toString());
        next.insert("active", state.value("pending").toString());
        next.remove("pending");
        next.remove("approved");
        next.remove("review");
        next.remove("error");
        next.remove("offer");
        if (!writeState(next))
            throw tr("Could not activate the dictionary update in your user data folder.");

        previous.committed = true;
        ZKanji::originals.swap(originals);
        delete ZKanji::replaceDictionary(0, updated.release());
        error.clear();
        removeUnusedGenerations();
    }
    catch (const QString &message)
    {
        reportError(message);
    }
    catch (...)
    {
        reportError(tr("The downloaded dictionary or your study data could not be loaded for the update."));
    }
}

bool DictionaryUpdater::stageLocalVocabulary(Dictionary *dictionary)
{
    if (activeDirectory().isEmpty() || isChecking() || !validState)
        return false;

    QTemporaryDir directory(root + "/generation-XXXXXX");
    QJsonObject sources = manifest(activeDirectory()).value("sources").toObject();
    sources.remove("JMdict_e");
    if (!directory.isValid() || !QFile::copy(activeDirectory() + baseFile, directory.path() + baseFile) ||
        !dictionary->save(directory.path() + vocabularyFile) || !writeManifest(directory.path(), sources))
        return false;

    QJsonObject next = state;
    next.insert("pending", QFileInfo(directory.path()).fileName());
    next.insert("approved", true);
    next.remove("review");
    next.remove("error");
    next.remove("offer");
    if (!writeState(next))
        return false;

    directory.setAutoRemove(false);
    removeUnusedGenerations();
    error.clear();
    emit changed();
    return true;
}

QString DictionaryUpdater::installedDate(const QString &source) const
{
    const QJsonObject sources = manifest(activeDirectory()).value("sources").toObject();
    const QDate date = QDate::fromString(sources.value(source).toObject().value("date").toString(), Qt::ISODate);
    if (date.isValid())
        return formatDate(date);
    return tr("Source date unavailable");
}

QString DictionaryUpdater::vocabularyDate() const { return installedDate("JMdict_e"); }
QString DictionaryUpdater::kanjiDate() const { return installedDate("kanjidic"); }
QString DictionaryUpdater::radicalDate() const { return installedDate("radkfile"); }

QString DictionaryUpdater::lastChecked() const
{
    const QDateTime date = readTime(state, "lastChecked");
    return date.isValid() ? QLocale().toString(date.toLocalTime(), QLocale::ShortFormat) : tr("Never");
}

QString DictionaryUpdater::status() const
{
    if (!validState)
        return tr("The dictionary update status file could not be read.");
    if (isChecking())
        return tr("Checking EDRDG and preparing any available update…");
    if (!error.isEmpty())
        return tr("Dictionary update failed. %1").arg(error);
    if (state.value("approved").toBool() || (state.contains("pending") && !needsReview() &&
        Settings::data.dictionaryUpdateMode == DictionaryUpdateMode::Automatic))
        return tr("The update is ready for the next launch.");
    if (needsReview())
        return tr("Some saved words need replacements before this update can be installed.");
    if (state.contains("pending"))
        return tr("A dictionary update is ready to install.");
    if (activeDirectory().isEmpty())
        return tr("Using the bundled dictionary.");
    return tr("Your dictionary is up to date as of the last check.");
}

bool DictionaryUpdater::isChecking() const { return staging != nullptr; }
bool DictionaryUpdater::needsReview() const { return state.value("review").toBool(); }

bool DictionaryUpdater::canApprove() const
{
    return validState && state.contains("pending") && !isChecking() && !state.value("approved").toBool() &&
        (needsReview() || Settings::data.dictionaryUpdateMode != DictionaryUpdateMode::Automatic);
}

void DictionaryUpdater::reportError(const QString &message)
{
    error = message;
    QJsonObject next = state;
    next.insert("error", message);
    writeState(next);
    emit changed();
}

QString DictionaryUpdater::attribution()
{
    QFile notice(":/dictionary-licenses/Attribution.txt");
    return notice.open(QIODevice::ReadOnly) ? QString::fromUtf8(notice.readAll()).trimmed() : QString();
}

void DictionaryUpdater::showSources(QWidget *parent)
{
    QDialog dialog(parent);
    dialog.setWindowTitle(tr("Dictionary sources and licenses"));
    auto *layout = new QVBoxLayout(&dialog);
    auto *browser = new QTextBrowser(&dialog);
    browser->setOpenExternalLinks(true);
    browser->setSource(QUrl("qrc:/dictionary-licenses/Sources.html"));
    layout->addWidget(browser);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.resize(660, 490);
    dialog.exec();
}
