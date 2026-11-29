/*
** Copyright 2007-2013, 2017-2018 Sólyom Zoltán
** This file is part of zkanji, a free software released under the terms of the
** GNU General Public License version 3. See the file LICENSE for details.
**/

#ifndef COLORSETTINGS_H
#define COLORSETTINGS_H

#include <QColor>
#include <QPalette>

struct ColorSettings
{
    enum class Scheme { System, Light, Dark, Custom };
    enum SystemColorTypes { Bg, Text, SelBg, SelText, ScrollBg, ScrollHandle, SystemColorCount };

    Scheme scheme = Scheme::System;
    QPalette customBase;
    bool hasCustomBase = false;

    bool useinactive = true;

    QColor bg;
    QColor text;
    QColor selbg;
    QColor seltext;
    QColor bgi;
    QColor texti;
    QColor selbgi;
    QColor seltexti;
    QColor scrollbg;
    QColor scrollbgi;
    QColor scrollh;
    QColor scrollhi;

    enum UIColorTypes {
        Grid, StudyCorrect, StudyWrong, StudyNew,
        Inf, Attrib, Types, Notes,
        Fields, Dialects, KanaOnly, SentenceWord, KanjiTestPos,
        Oku, N5, N4, N3, N2, N1, KanjiNoWords,
        KanjiUnsorted, KanjiNoTranslation, KataBg, HiraBg,
        SimilarText, StrokeDot, KanjiExBg, Stat1, Stat2, Stat3, UIColorCount
    };

    QColor grid;

    QColor studycorrect;
    QColor studywrong;
    QColor studynew;

    QColor inf;
    QColor attrib;
    QColor types;
    QColor notes;
    QColor fields;
    QColor dialect;
    QColor kanaonly;
    QColor sentenceword;
    QColor kanjitestpos;

    QColor n5;
    QColor n4;
    QColor n3;
    QColor n2;
    QColor n1;

    QColor kanjinowords;
    QColor kanjiunsorted;
    QColor kanjinotranslation;

    QColor katabg;
    QColor hirabg;

    QColor similartext;
    QColor strokedot;
    QColor kanjiexbg;

    QColor stat1;
    QColor stat2;
    QColor stat3;

    bool coloroku = true;
    QColor okucolor;

    // Which default colors to return, ldef for light or ddef for dark theme.
    bool lighttheme = true;
};

namespace Settings
{
    extern ColorSettings colors;

    QColor ColorSettings::*systemColorMember(ColorSettings::SystemColorTypes type, bool active);
    QColor ColorSettings::*uiColorMember(ColorSettings::UIColorTypes type);

    bool isLightPalette(const QPalette &palette);
    QPalette builtInPalette(bool light);
    QPalette customPalette(const QPalette &system, const ColorSettings &custom);
    QColor defaultTextColor(const QPalette &palette, QPalette::ColorGroup group, ColorSettings::SystemColorTypes type);

    // Returns a foreground with at least the requested contrast where possible.
    QColor readableColor(QColor foreground, QColor background, QColor preferred, double contrast = 4.5);

    // Looks up colors for custom drawing using the effective widget or application palette.
    QColor textColor(const QPalette &pal, bool active, ColorSettings::SystemColorTypes type);
    QColor textColor(bool active, ColorSettings::SystemColorTypes type);
    QColor textColor(QWidget *w, ColorSettings::SystemColorTypes type);
    QColor textColor(ColorSettings::SystemColorTypes type);

    // The contextual overload adjusts default foregrounds for the surface they are drawn on.
    QColor uiColor(ColorSettings::UIColorTypes type);
    QColor uiColor(ColorSettings::UIColorTypes type, QColor background, QColor foreground);
    // Applies a semantic text color to a label and refreshes it when settings change.
    // Calling without a role clears the color.
    void setUiTextColor(QWidget *widget, ColorSettings::UIColorTypes type = ColorSettings::UIColorCount);

    QColor defUiColor(ColorSettings::UIColorTypes type, const QPalette &palette);
    bool colorOkurigana();
}

#endif // COLORSETTINGS_H

