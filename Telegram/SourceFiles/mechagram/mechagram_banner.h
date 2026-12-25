/*
This file is part of Mechagram Desktop, based on Telegram Desktop.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class PeerData;

namespace Window {
class SessionController;
} // namespace Window

namespace Mechagram {

// The height of a prepared banner for a width of one. The apps show the
// upper part of it in a shorter header.
inline constexpr auto kBannerAspect = 1.15;

// The cover picture behind the whole header of a profile.
struct Banner {
	QImage image;
	QColor edge; // Dark enough for white text over it.
	float64 scrim = 0.; // How much the lower half is darkened.
};

// The picture known now, null without one. Asks the server for a newer one.
[[nodiscard]] const Banner *BannerFor(not_null<PeerData*> peer);
[[nodiscard]] rpl::producer<> BannerChanges(not_null<PeerData*> peer);
void PaintBanner(QPainter &p, const Banner &banner, QSize size);

[[nodiscard]] bool CanChangeBanner(not_null<PeerData*> peer);
void ShowBannerBox(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> peer);

} // namespace Mechagram
