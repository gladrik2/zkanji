/*
** This file is part of zkanji, a free software released under the terms of the
** GNU General Public License version 3. See the file LICENSE for details.
**/

#include <QGuiApplication>
#include <QImage>
#include <QLibrary>
#include <utility>
#include "gtkpalette.h"
#include "colorsettings.h"
#include "zui.h"
#include <X11/Xlib.h>

namespace
{
    struct GtkSettings;
    struct GtkStyleContext;
    struct GtkWidget;
    struct GtkWidgetPath;
    struct Cairo;
    struct CairoSurface;
    struct GtkRgba { double red, green, blue, alpha; };
    using SignalCallback = void (*)();
    using ClosureNotify = void (*)(void *, void *);

    // Only public GTK 3, GObject and Cairo APIs are used. Resolving them together
    // keeps the application usable on Linux installations without GTK 3.
#define GTK_PALETTE_FUNCTIONS(F) \
    F(void, gtk_disable_setlocale, ()) \
    F(void, gdk_set_allowed_backends, (const char *)) \
    F(int, gtk_init_check, (int *, char ***)) \
    F(GtkSettings *, gtk_settings_get_default, ()) \
    F(unsigned long, g_signal_connect_data, (void *, const char *, SignalCallback, void *, ClosureNotify, int)) \
    F(void, g_signal_handler_disconnect, (void *, unsigned long)) \
    F(void, g_object_unref, (void *)) \
    F(GtkWidget *, gtk_window_new, (int)) \
    F(GtkWidget *, gtk_box_new, (int, int)) \
    F(GtkWidget *, gtk_entry_new, ()) \
    F(GtkWidget *, gtk_button_new, ()) \
    F(void, gtk_container_add, (void *, GtkWidget *)) \
    F(void, gtk_widget_destroy, (GtkWidget *)) \
    F(std::size_t, gtk_widget_get_type, ()) \
    F(GtkStyleContext *, gtk_widget_get_style_context, (GtkWidget *)) \
    F(GtkStyleContext *, gtk_style_context_new, ()) \
    F(const GtkWidgetPath *, gtk_style_context_get_path, (GtkStyleContext *)) \
    F(void, gtk_style_context_set_path, (GtkStyleContext *, const GtkWidgetPath *)) \
    F(void, gtk_style_context_set_parent, (GtkStyleContext *, GtkStyleContext *)) \
    F(void, gtk_style_context_set_state, (GtkStyleContext *, unsigned int)) \
    F(void, gtk_style_context_get_color, (GtkStyleContext *, unsigned int, GtkRgba *)) \
    F(int, gtk_style_context_lookup_color, (GtkStyleContext *, const char *, GtkRgba *)) \
    F(GtkWidgetPath *, gtk_widget_path_new, ()) \
    F(GtkWidgetPath *, gtk_widget_path_copy, (const GtkWidgetPath *)) \
    F(int, gtk_widget_path_append_type, (GtkWidgetPath *, std::size_t)) \
    F(void, gtk_widget_path_iter_set_object_name, (GtkWidgetPath *, int, const char *)) \
    F(void, gtk_widget_path_iter_add_class, (GtkWidgetPath *, int, const char *)) \
    F(void, gtk_widget_path_unref, (GtkWidgetPath *)) \
    F(CairoSurface *, cairo_image_surface_create_for_data, (unsigned char *, int, int, int, int)) \
    F(Cairo *, cairo_create, (CairoSurface *)) \
    F(void, cairo_destroy, (Cairo *)) \
    F(void, cairo_surface_flush, (CairoSurface *)) \
    F(void, cairo_surface_destroy, (CairoSurface *)) \
    F(void, gtk_render_background, (GtkStyleContext *, Cairo *, double, double, double, double))

    enum GtkState {
        Normal = 0,
        Selected = 1 << 2,
        Insensitive = 1 << 3,
        Focused = 1 << 5,
        Backdrop = 1 << 6
    };
}

struct GtkDesktopPalette::Implementation
{
    QLibrary library{QStringLiteral("gtk-3"), 0};
    std::function<void()> changed;
    GtkSettings *settings = nullptr;
    unsigned long themeChanged = 0;
    unsigned long darkPreferenceChanged = 0;

#define DECLARE(result, name, args) result (*name) args = nullptr;
    GTK_PALETTE_FUNCTIONS(DECLARE)
#undef DECLARE

    explicit Implementation(std::function<void()> handler) : changed(std::move(handler))
    {
        // GTK needs its code and registered types to stay loaded until the process exits.
        library.setLoadHints(QLibrary::PreventUnloadHint);
        if (!library.load())
            return;

#define RESOLVE(result, name, args) \
        name = reinterpret_cast<decltype(name)>(library.resolve(#name)); \
        if (!name) return;
        GTK_PALETTE_FUNCTIONS(RESOLVE)
#undef RESOLVE

        settings = gtk_settings_get_default();
        if (!settings)
        {
            gtk_disable_setlocale();
            gdk_set_allowed_backends("x11");

            // GTK installs an Xlib error handler during initialization. Keep Qt's handler.
            const auto originalHandler = XSetErrorHandler(nullptr);
            const bool initialized = gtk_init_check(nullptr, nullptr);
            XSetErrorHandler(originalHandler);
            if (!initialized)
                return;
            settings = gtk_settings_get_default();
        }
        if (settings)
        {
            const auto callback = reinterpret_cast<SignalCallback>(notify);
            themeChanged = g_signal_connect_data(settings, "notify::gtk-theme-name", callback, this, nullptr, 0);
            darkPreferenceChanged = g_signal_connect_data(settings, "notify::gtk-application-prefer-dark-theme", callback, this, nullptr, 0);
        }
    }

    ~Implementation()
    {
        if (themeChanged)
            g_signal_handler_disconnect(settings, themeChanged);
        if (darkPreferenceChanged)
            g_signal_handler_disconnect(settings, darkPreferenceChanged);
    }

    static void notify(GtkSettings *, void *, void *data)
    {
        static_cast<Implementation *>(data)->changed();
    }

    GtkStyleContext *node(const char *name, GtkStyleContext *parent = nullptr) const
    {
        GtkWidgetPath *path = parent ? gtk_widget_path_copy(gtk_style_context_get_path(parent)) : gtk_widget_path_new();
        const int pos = gtk_widget_path_append_type(path, gtk_widget_get_type());
        gtk_widget_path_iter_set_object_name(path, pos, name);
        if (!parent)
            gtk_widget_path_iter_add_class(path, pos, "background");
        GtkStyleContext *context = gtk_style_context_new();
        gtk_style_context_set_path(context, path);
        if (parent)
            gtk_style_context_set_parent(context, parent);
        gtk_widget_path_unref(path);
        return context;
    }

    QColor foreground(GtkStyleContext *context, unsigned int state, QColor background) const
    {
        GtkRgba rgba;
        gtk_style_context_get_color(context, state, &rgba);
        return mixColors(QColor::fromRgbF(rgba.red, rgba.green, rgba.blue), background, rgba.alpha);
    }

    QColor namedColor(GtkStyleContext *context, const char *name, QColor fallback) const
    {
        GtkRgba rgba;
        if (!gtk_style_context_lookup_color(context, name, &rgba))
            return fallback;
        return mixColors(QColor::fromRgbF(rgba.red, rgba.green, rgba.blue), fallback, rgba.alpha);
    }

    QColor background(GtkStyleContext *context, unsigned int state, QColor parent) const
    {
        // Rendering also handles gradients, background images, and transparent widgets.
        QImage image(24, 24, QImage::Format_ARGB32_Premultiplied);
        image.fill(parent);
        CairoSurface *surface = cairo_image_surface_create_for_data(image.bits(), 0, image.width(), image.height(), image.bytesPerLine());
        Cairo *painter = cairo_create(surface);
        gtk_style_context_set_state(context, state);
        gtk_render_background(context, painter, 0, 0, image.width(), image.height());
        cairo_destroy(painter);
        cairo_surface_flush(surface);
        cairo_surface_destroy(surface);
        return image.pixelColor(image.width() / 2, image.height() / 2);
    }

    QPalette palette(const QPalette &fallback) const
    {
        if (!settings)
            return fallback;

        GtkWidget *window = gtk_window_new(0);
        GtkWidget *box = gtk_box_new(1, 0);
        GtkWidget *entry = gtk_entry_new();
        GtkWidget *button = gtk_button_new();
        gtk_container_add(window, box);
        gtk_container_add(box, entry);
        gtk_container_add(box, button);

        GtkStyleContext *windowStyle = gtk_widget_get_style_context(window);
        GtkStyleContext *entryStyle = gtk_widget_get_style_context(entry);
        GtkStyleContext *buttonStyle = gtk_widget_get_style_context(button);
        GtkStyleContext *selectionStyle = node("selection", entryStyle);
        GtkStyleContext *tipStyle = node("tooltip");

        QPalette result = fallback;
        for (auto group : { QPalette::Active, QPalette::Inactive, QPalette::Disabled })
        {
            const bool disabled = group == QPalette::Disabled;
            const unsigned int state = disabled ? Insensitive : group == QPalette::Inactive ? Backdrop : Normal;
            const QColor windowBg = background(windowStyle, state, fallback.color(group, QPalette::Window));
            const QColor windowFg = foreground(windowStyle, state, windowBg);
            const QColor entryBg = background(entryStyle, state, windowBg);
            const QColor entryFg = foreground(entryStyle, state, entryBg);
            const QColor buttonBg = background(buttonStyle, state, windowBg);
            const QColor buttonFg = foreground(buttonStyle, state, buttonBg);
            const bool focused = group == QPalette::Active;
            const unsigned int selectionState = state | Selected | (focused ? Focused : Normal);
            QColor selectionBg = background(selectionStyle, selectionState, entryBg);
            QColor selectionFg = foreground(selectionStyle, selectionState, selectionBg);
            if (selectionBg == entryBg)
            {
                selectionBg = namedColor(selectionStyle, "theme_selected_bg_color", fallback.color(group, QPalette::Highlight));
                selectionFg = namedColor(selectionStyle, "theme_selected_fg_color", fallback.color(group, QPalette::HighlightedText));
            }
            const QColor tipBg = background(tipStyle, Normal, windowBg);
            const QColor tipFg = foreground(tipStyle, Normal, tipBg);

            const auto set = [&](QPalette::ColorRole role, QColor color) { result.setColor(group, role, color); };
            set(QPalette::Window, windowBg);
            set(QPalette::WindowText, Settings::readableColor(windowFg, windowBg, windowFg, disabled ? 3.0 : 4.5));
            set(QPalette::Base, entryBg);
            set(QPalette::Text, Settings::readableColor(entryFg, entryBg, windowFg, disabled ? 3.0 : 4.5));
            set(QPalette::Button, buttonBg);
            set(QPalette::ButtonText, Settings::readableColor(buttonFg, buttonBg, windowFg, disabled ? 3.0 : 4.5));
            set(QPalette::AlternateBase, mixColors(entryBg, entryFg, 0.95));
            set(QPalette::Highlight, selectionBg);
            set(QPalette::HighlightedText, Settings::readableColor(selectionFg, selectionBg, entryFg));
            set(QPalette::ToolTipBase, tipBg);
            set(QPalette::ToolTipText, Settings::readableColor(tipFg, tipBg, windowFg));
            set(QPalette::Light, mixColors(buttonBg, Qt::white, 0.85));
            set(QPalette::Midlight, mixColors(buttonBg, Qt::white, 0.93));
            set(QPalette::Mid, mixColors(buttonBg, Qt::black, 0.8));
            set(QPalette::Dark, mixColors(buttonBg, Qt::black, 0.65));
            set(QPalette::Shadow, mixColors(buttonBg, Qt::black, 0.45));
            const QColor link = Settings::readableColor(selectionBg, entryBg, entryFg);
            set(QPalette::Link, link);
            set(QPalette::LinkVisited, Settings::readableColor(mixColors(link, Qt::magenta, 0.7), entryBg, entryFg));
#if QT_VERSION >= QT_VERSION_CHECK(5, 12, 0)
            set(QPalette::PlaceholderText, Settings::readableColor(mixColors(entryFg, entryBg, 0.6), entryBg, entryFg, 3.0));
#endif
        }

        g_object_unref(tipStyle);
        g_object_unref(selectionStyle);
        gtk_widget_destroy(window);
        return result;
    }
};

GtkDesktopPalette::GtkDesktopPalette(std::function<void()> changed)
    : impl(new Implementation(std::move(changed)))
{
}

GtkDesktopPalette::~GtkDesktopPalette() = default;

QPalette GtkDesktopPalette::palette(const QPalette &fallback) const
{
    return impl->palette(fallback);
}
