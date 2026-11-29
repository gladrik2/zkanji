/*
** Copyright 2007-2013, 2017-2018 Sólyom Zoltán
** This file is part of zkanji, a free software released under the terms of the
** GNU General Public License version 3. See the file LICENSE for details.
**/

#include <QMessageBox>
#include "importreplaceform.h"
#include "ui_importreplaceform.h"
#include "zui.h"
#include "zevents.h"
#include "words.h"
#include "zkanjimain.h"
#include "zdictionarymodel.h"
#include "globalui.h"


//-------------------------------------------------------------


LabelDialog::LabelDialog(QWidget *parent) : base(parent)
{
    setWindowTitle("zkanji");
    QHBoxLayout *ly = new QHBoxLayout(this);
    lb = new QLabel(this);
    lb->setText(tr("Looking for differences in the dictionaries. Please wait..."));
    ly->addWidget(lb);
    setAttribute(Qt::WA_QuitOnClose, false);

    gUI->scaleWidget(this);
}

LabelDialog::~LabelDialog()
{

}


//-------------------------------------------------------------


ImportReplaceForm::ImportReplaceForm(Dictionary *olddir, Dictionary *newdir, QWidget *parent) : base(parent), ui(new Ui::ImportReplaceForm), model(nullptr), olddir(olddir), owndir(newdir == nullptr), newdir(newdir)
{
    ui->setupUi(this);

    gUI->scaleWidget(this);

    setAttribute(Qt::WA_QuitOnClose, false);

    model = new DictionaryWordListItemModel(ui->missingTable);
    ui->missingTable->setModel(model);
    connect(ui->missingTable, &ZDictionaryListView::currentRowChanged, this, &ImportReplaceForm::missingRowChanged);

    connect(ui->finishButton, &QPushButton::clicked, this, &ImportReplaceForm::close);
    connect(ui->dict, &DictionaryWidget::rowChanged, this, &ImportReplaceForm::dictRowChanged);
    connect(ui->useButton, &QPushButton::clicked, this, &ImportReplaceForm::useClicked);
    connect(ui->skipButton, &QPushButton::clicked, this, &ImportReplaceForm::skipClicked);

    ui->missingTable->assignStatusBar(ui->status);
}

ImportReplaceForm::~ImportReplaceForm()
{
    //delete orig;
    delete ui;
}

bool ImportReplaceForm::exec()
{
    dlg.show();

    qApp->postEvent(this, new StartEvent());

    showModal();
    //loop.exec();

    // Operation cancelled.
    if (ui->missingTable->currentRow() != -1)
    {
        if (owndir)
            delete newdir;
        newdir = nullptr;
        return false;
    }

    return true;
}

std::map<int, int>& ImportReplaceForm::changes()
{
    return list;
}

Dictionary* ImportReplaceForm::dictionary()
{
    return newdir;
}

OriginalWordsList& ImportReplaceForm::originals()
{
    return orig;
}

void ImportReplaceForm::closeEvent(QCloseEvent *e)
{
    if (ui->missingTable->currentRow() != -1)
    {
        int r = showAndReturn("zkanji", tr("Replacement was not selected for every word."), tr("Those words will be removed from groups and study data. Are you sure?\nSelect \"%1\" to keep the old dictionary and update your data later.").arg(tr("Abort update")),
                { { tr("Yes"), QMessageBox::YesRole },
                  { tr("Don't close"), QMessageBox::NoRole },
                  { tr("Abort update"), QMessageBox::RejectRole } });

        if (r == 1)
        {
            e->ignore();
            base::closeEvent(e);
            return;
        }

        if (r == 0)
            ui->missingTable->setCurrentRow(-1);
    }

    // Use event->ignore() to prevent closing.
    e->accept();

    base::closeEvent(e);
    //if (!e->isAccepted())
    //    return;

    //// Notifies the event loop that makes this window behave like a dialog.
    //loop.quit();
}

bool ImportReplaceForm::event(QEvent *e)
{
    if (e->type() == StartEvent::Type())
    {
        if (!init())
        {
            QMessageBox::information(nullptr, "zkanji", tr("Every used word were found in the new dictionary. No need for user input."));

            closeCancel();
        }
        //    loop.exit();

        return true;
    }
    return base::event(e);
}

void ImportReplaceForm::dictRowChanged(int row, int /*oldrow*/)
{
    ui->useButton->setEnabled(row != -1);
}

void ImportReplaceForm::useClicked()
{
    list[model->indexes(ui->missingTable->currentRow())] = ui->dict->currentIndex();

    if (ui->missingTable->currentRow() == model->rowCount() - 1)
    {
        ui->missingTable->setCurrentRow(-1);
        return;
    }

    ui->missingTable->setCurrentRow(ui->missingTable->currentRow() + 1);
}

void ImportReplaceForm::skipClicked()
{
    if (ui->missingTable->currentRow() == model->rowCount() - 1)
    {
        ui->missingTable->setCurrentRow(-1);
        return;
    }

    ui->missingTable->setCurrentRow(ui->missingTable->currentRow() + 1);
}

void ImportReplaceForm::missingRowChanged(int row, int /*prev*/)
{
    if (row == -1)
    {
        ui->finishButton->setText(tr("Finish"));
        ui->dict->setSearchText(QString());
        ui->useButton->setEnabled(false);
        ui->skipButton->setEnabled(false);
    }
    else
    {
        ui->finishButton->setText(tr("Cancel Update"));
        ui->dict->setSearchText(model->items(row)->kana.toQStringRaw());
        ui->useButton->setEnabled(ui->dict->currentRow() != -1);
        ui->skipButton->setEnabled(true);
    }
}

bool ImportReplaceForm::init()
{
    if (owndir)
    {
        if (olddir != ZKanji::dictionary(0))
            throw "Import replace without a passed old dictionary. Only the base dictionary can be updated this way.";

        newdir = new Dictionary;
        newdir->loadFile(ZKanji::appFolder() + "/data/English.zkj", true, true);

        // This is only true if the user replaces the data file while the program is loading,
        // after it found a correct version. Let it throw to quit.
        if (newdir->pre2015())
            throw "Cannot import old file format";
    }

    prepareUpdate(olddir, newdir, orig, list);
    dlg.hide();
    return showMissingWords();
}

void ImportReplaceForm::prepareUpdate(Dictionary *current, Dictionary *replacement,
    OriginalWordsList &originals, std::map<int, int> &changes)
{
    for (int ix = 0, size = tosigned(ZKanji::originals.size()); ix != size; ++ix)
    {
        const OriginalWord *original = ZKanji::originals.items(ix);
        WordEntry *word = current->wordEntry(original->index);
        int index = replacement->findKanjiKanaWord(original->kanji, original->kana);
        if (index == -1)
        {
            // An edited word removed upstream is still a personal dictionary entry.
            index = replacement->addWordCopy(word, false);
            originals.createAdded(index, original->kanji.data(), original->kana.data());
            continue;
        }

        WordEntry *updated = replacement->wordEntry(index);
        WordEntry edit = *word;
        if (current->pre2015())
        {
            edit.inf = updated->inf;
            edit.freq = updated->freq;
        }
        if (!ZKanji::sameWord(&edit, updated))
        {
            originals.createModified(index, updated);
            replacement->cloneWordData(index, &edit, false, false);
        }
    }

    std::vector<int> used;
    current->listUsedWords(used);
    changes = replacement->mapWords(current, used);
}

bool ImportReplaceForm::reviewUpdate(std::map<int, int> &changes)
{
    list.swap(changes);
    if (showMissingWords())
        showModal();
    bool accepted = ui->missingTable->currentRow() == -1;
    list.swap(changes);
    return accepted;
}

bool ImportReplaceForm::showMissingWords()
{
    std::vector<int> missing;
    for (const auto &mapping : list)
        if (mapping.second == -1)
            missing.push_back(mapping.first);
    if (missing.empty())
        return false;

    ui->dict->setDictionary(newdir);
    model->setWordList(olddir, std::move(missing));
    ui->missingTable->setCurrentRow(0);
    return true;
}
