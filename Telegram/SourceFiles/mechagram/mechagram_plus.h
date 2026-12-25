/*
This file is part of Mechagram Desktop, based on Telegram Desktop.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

#include <QtCore/QByteArray>
#include <QtCore/QString>
#include <QtGui/QColor>
#include <QtGui/QImage>

class PeerData;
class Painter;

namespace Main {
class Session;
} // namespace Main

namespace Ui {
class FlatLabel;
class RpWidget;
} // namespace Ui

namespace Window {
class SessionController;
} // namespace Window

namespace Mechagram {

// An animated avatar frame: one picture with all its steps in a grid.
struct PlusFrame {
	QString id;
	QString title;
	QString src;
	QString smallSrc;
	int cols = 1;
	int rows = 1;
	int count = 1;
	float64 fps = 16.;
};

// What a subscriber of Mechagram Premium has chosen.
struct PlusLook {
	QString frameId;
	bool colored = false;
	QColor first;
	QColor second;
};

// Null for everyone without the subscription.
[[nodiscard]] const PlusLook *PlusFor(PeerData *peer);
[[nodiscard]] const std::vector<PlusFrame> &PlusFrames();
[[nodiscard]] rpl::producer<> PlusChanges();
[[nodiscard]] rpl::producer<bool> PlusValue(not_null<PeerData*> peer);
void PlusRefresh();

// While it is alive the animated decorations painted on this thread ask
// this widget for their next step. Without it they are painted still.
class PaintScope final {
public:
	explicit PaintScope(not_null<QWidget*> widget);
	PaintScope(const PaintScope &other) = delete;
	PaintScope &operator=(const PaintScope &other) = delete;
	~PaintScope();

private:
	QWidget *_was = nullptr;

};

// The frame goes over the userpic and a little wider. The circle in
// "exclude" (the online mark) is left as it is.
void PaintFrame(
	QPainter &p,
	const QString &frameId,
	QRect userpic,
	QRectF exclude = QRectF());
void PaintFrameFor(
	QPainter &p,
	PeerData *peer,
	QRect userpic,
	QRectF exclude = QRectF());

// Paints what "paint" paints in the running colors. The key must be
// different for different texts in the same rect size.
void PaintColoredName(
	QPainter &p,
	const PlusLook &look,
	QRect rect,
	const QString &key,
	Fn<void(Painter&)> paint);

// Returns false if the name has no colors and nothing was painted.
bool PaintNameFor(
	QPainter &p,
	PeerData *peer,
	QRect rect,
	const QString &text,
	Fn<void(Painter&)> paint);

// For names and userpics that are widgets. Without "manageColor" the owner
// of the label hides its plain text itself.
void AddNameOverlay(
	not_null<Ui::RpWidget*> parent,
	not_null<Ui::FlatLabel*> label,
	not_null<PeerData*> peer,
	bool manageColor = true);
void AddFrameOverlay(
	not_null<Ui::RpWidget*> parent,
	not_null<Ui::RpWidget*> userpic,
	not_null<PeerData*> peer);

void PaintBadge(QPainter &p, QRect rect);
void ShowPlusInfo(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> peer);

// Mechagram service requests. "done" gets the body and the HTTP code,
// zero if there was no answer at all.
using ServiceDone = Fn<void(QByteArray body, int code)>;
void ServiceGet(const QString &path, ServiceDone done);

// The same data that a bot web app gets signs these requests.
void SignedGet(
	not_null<Main::Session*> session,
	const QString &path,
	ServiceDone done);
void SignedPost(
	not_null<Main::Session*> session,
	const QString &path,
	const QByteArray &contentType,
	const QByteArray &body,
	ServiceDone done);

[[nodiscard]] QString ServiceMessage(
	const QByteArray &body,
	const QString &fallback);

} // namespace Mechagram
