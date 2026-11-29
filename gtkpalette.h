/*
** This file is part of zkanji, a free software released under the terms of the
** GNU General Public License version 3. See the file LICENSE for details.
**/

#ifndef GTKPALETTE_H
#define GTKPALETTE_H

#include <QPalette>
#include <functional>
#include <memory>

// Optional palette provider for GTK desktops under X11, when the Qt platform theme
// does not supply desktop colors. GTK is loaded at runtime.
class GtkDesktopPalette
{
public:
    explicit GtkDesktopPalette(std::function<void()> changed);
    ~GtkDesktopPalette();

    // Returns the Qt fallback unchanged if GTK is unavailable.
    QPalette palette(const QPalette &fallback) const;

private:
    struct Implementation;
    std::unique_ptr<Implementation> impl;
};

#endif
