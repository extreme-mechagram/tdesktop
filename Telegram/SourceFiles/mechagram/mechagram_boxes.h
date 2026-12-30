/*
This file is part of Mechagram Desktop, based on Telegram Desktop.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#pragma once

class PeerData;
class UserData;

namespace Main {
class Session;
} // namespace Main

namespace Window {
class SessionController;
} // namespace Window

namespace Mechagram {

// The server says whether it has the new features.
[[nodiscard]] bool FeaturesEnabled(not_null<Main::Session*> session);

void ShowPlusBox(not_null<Window::SessionController*> controller);
void ShowPlusStyleBox(not_null<Window::SessionController*> controller);
void ShowPlusInfoBox(
	not_null<Window::SessionController*> controller,
	const QString &name);
void ShowQuestsBox(not_null<Window::SessionController*> controller);
void ShowMarket(not_null<Window::SessionController*> controller);

[[nodiscard]] bool CanTransferStars(not_null<PeerData*> peer);
void ShowTransferBox(
	not_null<Window::SessionController*> controller,
	not_null<UserData*> user);

} // namespace Mechagram
