/*
This file is part of Mechagram Desktop, based on Telegram Desktop.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "mechagram/mechagram_plus.h"

#include "apiwrap.h"
#include "base/algorithm.h"
#include "base/timer.h"
#include "data/data_peer.h"
#include "data/data_peer_id.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "main/main_session.h"
#include "mechagram/mechagram_boxes.h"
#include "settings.h"
#include "ui/painter.h"
#include "ui/power_saving.h"
#include "ui/rp_widget.h"
#include "ui/style/style_core.h"
#include "ui/text/text.h"
#include "ui/text/text_options.h"
#include "ui/widgets/labels.h"
#include "window/window_session_controller.h"

#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QPointer>
#include <QtCore/QUrl>
#include <QtCore/QUrlQuery>
#include <QtGui/QGuiApplication>
#include <QtNetwork/QNetworkAccessManager>
#include <QtNetwork/QNetworkReply>
#include <QtNetwork/QNetworkRequest>
#include <QtWidgets/QApplication>

namespace Mechagram {
namespace {

constexpr auto kRefreshPeriod = 60 * crl::time(1000);
constexpr auto kImageRetryPeriod = 60 * crl::time(1000);
constexpr auto kSignedDataLifetime = 30 * 60 * crl::time(1000);
constexpr auto kAnimationStep = crl::time(62);
constexpr auto kInactiveCheckPeriod = crl::time(500);
constexpr auto kNamePeriod = crl::time(3000);
constexpr auto kGlintPeriod = crl::time(4000);
constexpr auto kGlintPart = 0.35;
constexpr auto kFrameScale = 1.3;
constexpr auto kMinUserpicSize = 30;
constexpr auto kImagesLimit = int64(96 * 1024 * 1024);
constexpr auto kNameMasksLimit = 300;
constexpr auto kRequestTimeout = 20 * 1000;

const auto kServicePath
	= u"musordrop-preview-wYpp6_w2z87hOPBuHjZ73DzniFBb222J/"_q;
const auto kServiceBot = u"musordrop_bot"_q;

// The relay first: some providers stall pictures from the server itself.
[[nodiscard]] const std::vector<QString> &ServiceHosts() {
	static const auto result = std::vector<QString>{
		u"https://89-208-210-127.sslip.io/"_q,
		u"https://mechagram.dev/"_q,
	};
	return result;
}

QWidget *PaintWidget = nullptr;

struct ServiceRequest {
	QString path;
	QByteArray signedData;
	QByteArray contentType;
	QByteArray body;
	bool post = false;
};

void SendRequest(ServiceRequest request, int hostIndex, ServiceDone done) {
	static const auto manager = QPointer<QNetworkAccessManager>(
		new QNetworkAccessManager(qApp));
	const auto &hosts = ServiceHosts();
	if (!manager || hostIndex >= int(hosts.size())) {
		done(QByteArray(), 0);
		return;
	}
	auto prepared = QNetworkRequest(
		QUrl(hosts[hostIndex] + kServicePath + request.path));
	prepared.setTransferTimeout(kRequestTimeout);
	if (!request.signedData.isEmpty()) {
		prepared.setRawHeader("X-Telegram-Init-Data", request.signedData);
	}
	if (!request.contentType.isEmpty()) {
		prepared.setHeader(
			QNetworkRequest::ContentTypeHeader,
			QString::fromLatin1(request.contentType));
	}
	const auto hostsCount = int(hosts.size());
	const auto reply = request.post
		? manager->post(prepared, request.body)
		: manager->get(prepared);
	QObject::connect(reply, &QNetworkReply::finished, reply, [=] {
		const auto code = reply->attribute(
			QNetworkRequest::HttpStatusCodeAttribute).toInt();
		const auto body = reply->readAll();
		reply->deleteLater();
		if ((!code || code >= 500) && hostIndex + 1 < hostsCount) {
			SendRequest(request, hostIndex + 1, done);
		} else {
			done(body, code);
		}
	});
}

[[nodiscard]] QString CacheFolder() {
	return cWorkingDir() + u"tdata/mechagram/"_q;
}

[[nodiscard]] QByteArray ReadCached(const QString &name) {
	auto file = QFile(CacheFolder() + name);
	return file.open(QIODevice::ReadOnly) ? file.readAll() : QByteArray();
}

void WriteCached(const QString &name, const QByteArray &content) {
	QDir().mkpath(CacheFolder());
	auto file = QFile(CacheFolder() + name);
	if (file.open(QIODevice::WriteOnly)) {
		file.write(content);
	}
}

[[nodiscard]] bool SafeFileName(const QString &name) {
	return !name.isEmpty()
		&& !name.startsWith('.')
		&& ranges::all_of(name, [](QChar ch) {
			return (ch >= 'a' && ch <= 'z')
				|| (ch >= 'A' && ch <= 'Z')
				|| (ch >= '0' && ch <= '9')
				|| (ch == '_')
				|| (ch == '-')
				|| (ch == '.');
		});
}

class Plus final {
public:
	[[nodiscard]] static Plus &Instance();

	[[nodiscard]] const PlusLook *look(uint64 userId);
	[[nodiscard]] const std::vector<PlusFrame> &frames();
	[[nodiscard]] rpl::producer<> changes() const {
		return _changes.events();
	}
	void refresh();

	// Null while the picture is not here.
	[[nodiscard]] QImage image(const QString &name);
	[[nodiscard]] bool loading(const QString &name) const;

	void requestRepaint(not_null<QWidget*> widget, QRect rect);

private:
	struct Picture {
		QImage image;
		crl::time used = 0;
		crl::time failed = 0;
		bool loading = false;
	};
	struct Repaint {
		QPointer<QWidget> widget;
		QRect rect;
	};

	Plus();

	void refreshIfNeeded();
	bool apply(const QByteArray &content);
	void load(const QString &name, bool fromCache);
	void loaded(const QString &name, QImage image);
	void repaint();

	std::vector<PlusFrame> _frames;
	base::flat_map<uint64, PlusLook> _looks;
	QByteArray _content;
	crl::time _requested = 0;
	rpl::event_stream<> _changes;

	base::flat_map<QString, Picture> _pictures;

	std::vector<Repaint> _repaints;
	base::Timer _repaintTimer;

};

Plus &Plus::Instance() {
	// Never destroyed: widgets may be painted till the very end.
	static const auto result = new Plus();
	return *result;
}

Plus::Plus() : _repaintTimer([=] { repaint(); }) {
	const auto cached = ReadCached(u"plus.json"_q);
	if (!cached.isEmpty()) {
		apply(cached);
	}
}

const PlusLook *Plus::look(uint64 userId) {
	refreshIfNeeded();
	const auto i = _looks.find(userId);
	return (i != end(_looks)) ? &i->second : nullptr;
}

const std::vector<PlusFrame> &Plus::frames() {
	refreshIfNeeded();
	return _frames;
}

void Plus::refreshIfNeeded() {
	const auto now = crl::now();
	if (!_requested || now - _requested >= kRefreshPeriod) {
		refresh();
	}
}

void Plus::refresh() {
	_requested = crl::now();
	ServiceGet(u"api/plus/public"_q, [=](QByteArray body, int code) {
		if (code != 200 || body == _content || !apply(body)) {
			return;
		}
		WriteCached(u"plus.json"_q, body);
		_changes.fire({});
		for (const auto widget : QApplication::allWidgets()) {
			if (widget->isVisible()) {
				widget->update();
			}
		}
	});
}

bool Plus::apply(const QByteArray &content) {
	const auto document = QJsonDocument::fromJson(content);
	if (!document.isObject()) {
		return false;
	}
	const auto object = document.object();
	auto frames = std::vector<PlusFrame>();
	for (const auto &value : object.value(u"frames"_q).toArray()) {
		const auto entry = value.toObject();
		auto frame = PlusFrame{
			.id = entry.value(u"id"_q).toString(),
			.title = entry.value(u"title"_q).toString(),
			.src = entry.value(u"src"_q).toString(),
			.smallSrc = entry.value(u"small"_q).toString(),
			.cols = entry.value(u"cols"_q).toInt(),
			.rows = entry.value(u"rows"_q).toInt(),
			.count = entry.value(u"count"_q).toInt(),
			.fps = entry.value(u"fps"_q).toDouble(),
		};
		if (!frame.id.isEmpty()
			&& SafeFileName(frame.src)
			&& SafeFileName(frame.smallSrc)
			&& frame.cols > 0
			&& frame.rows > 0
			&& frame.count > 0
			&& frame.count <= frame.cols * frame.rows) {
			frames.push_back(std::move(frame));
		}
	}
	auto looks = base::flat_map<uint64, PlusLook>();
	const auto users = object.value(u"users"_q).toObject();
	for (auto i = users.begin(); i != users.end(); ++i) {
		const auto id = i.key().toULongLong();
		if (!id) {
			continue;
		}
		const auto entry = i.value().toObject();
		const auto colors = entry.value(u"c"_q).toArray();
		auto look = PlusLook{ .frameId = entry.value(u"f"_q).toString() };
		if (colors.size() == 2) {
			look.first = QColor(colors.at(0).toString());
			look.second = QColor(colors.at(1).toString());
			look.colored = look.first.isValid() && look.second.isValid();
		}
		looks.emplace(id, std::move(look));
	}
	_content = content;
	_frames = std::move(frames);
	_looks = std::move(looks);
	return true;
}

bool Plus::loading(const QString &name) const {
	const auto i = _pictures.find(name);
	return (i != end(_pictures)) && i->second.loading;
}

QImage Plus::image(const QString &name) {
	const auto now = crl::now();
	auto &picture = _pictures[name];
	picture.used = now;
	if (picture.image.isNull()
		&& !picture.loading
		&& (!picture.failed || now - picture.failed >= kImageRetryPeriod)) {
		picture.loading = true;
		load(name, true);
	}
	return picture.image;
}

void Plus::load(const QString &name, bool fromCache) {
	const auto decode = [=](QByteArray content, Fn<void(QImage)> done) {
		crl::async([=] {
			const auto bytes = fromCache ? ReadCached(name) : content;
			auto image = bytes.isEmpty()
				? QImage()
				: QImage::fromData(bytes);
			if (!image.isNull()) {
				image = std::move(image).convertToFormat(
					QImage::Format_ARGB32_Premultiplied);
				if (!fromCache) {
					WriteCached(name, bytes);
				}
			}
			crl::on_main([=] { done(image); });
		});
	};
	if (fromCache) {
		decode(QByteArray(), [=](QImage image) {
			if (image.isNull()) {
				load(name, false);
			} else {
				loaded(name, image);
			}
		});
		return;
	}
	ServiceGet(u"api/plus/frames/"_q + name, [=](QByteArray body, int code) {
		if (code != 200) {
			loaded(name, QImage());
			return;
		}
		decode(body, [=](QImage image) { loaded(name, image); });
	});
}

void Plus::loaded(const QString &name, QImage image) {
	auto &picture = _pictures[name];
	picture.loading = false;
	picture.failed = image.isNull() ? crl::now() : 0;
	picture.image = std::move(image);
	while (true) {
		auto total = int64(0);
		auto oldest = end(_pictures);
		for (auto i = begin(_pictures); i != end(_pictures); ++i) {
			if (i->second.image.isNull()) {
				continue;
			}
			total += i->second.image.sizeInBytes();
			if (i->first != name
				&& (oldest == end(_pictures)
					|| i->second.used < oldest->second.used)) {
				oldest = i;
			}
		}
		if (total <= kImagesLimit || oldest == end(_pictures)) {
			break;
		}
		_pictures.erase(oldest);
	}
}

void Plus::requestRepaint(not_null<QWidget*> widget, QRect rect) {
	const auto raw = widget.get();
	const auto i = ranges::find_if(_repaints, [&](const Repaint &entry) {
		return (entry.widget.data() == raw) && (entry.rect == rect);
	});
	if (i == end(_repaints)) {
		_repaints.push_back({ raw, rect });
	}
	if (!_repaintTimer.isActive()) {
		_repaintTimer.callOnce(kAnimationStep);
	}
}

void Plus::repaint() {
	if (QGuiApplication::applicationState() != Qt::ApplicationActive) {
		// Nobody looks at it, wait without repainting.
		_repaintTimer.callOnce(kInactiveCheckPeriod);
		return;
	}
	for (const auto &entry : base::take(_repaints)) {
		if (const auto widget = entry.widget.data()) {
			widget->update(entry.rect);
		}
	}
}

[[nodiscard]] bool Animated() {
	return PaintWidget && !PowerSaving::On(PowerSaving::kEmojiStatus);
}

void RequestRepaint(QPainter &p, QRectF rect) {
	if (PaintWidget) {
		Plus::Instance().requestRepaint(
			PaintWidget,
			p.worldTransform().mapRect(rect).toAlignedRect().marginsAdded(
				{ 1, 1, 1, 1 }));
	}
}

struct NameMask {
	QImage letters; // Where the colors go.
	QImage other; // Emoji, they keep their own colors.
	bool hasOther = false;
};

[[nodiscard]] NameMask PrepareNameMask(
		QRect rect,
		Fn<void(Painter&)> paint) {
	const auto ratio = style::DevicePixelRatio();
	const auto render = [&](QColor color) {
		auto result = QImage(
			rect.size() * ratio,
			QImage::Format_ARGB32_Premultiplied);
		result.setDevicePixelRatio(ratio);
		result.fill(Qt::transparent);
		auto q = Painter(&result);
		q.translate(-rect.topLeft());
		q.setPen(color);
		paint(q);
		q.end();
		return result;
	};
	auto result = NameMask{
		.letters = render(Qt::white),
		.other = render(Qt::black),
	};
	const auto width = result.letters.width();
	for (auto y = 0; y != result.letters.height(); ++y) {
		const auto white = reinterpret_cast<QRgb*>(
			result.letters.scanLine(y));
		const auto black = reinterpret_cast<QRgb*>(
			result.other.scanLine(y));
		for (auto x = 0; x != width; ++x) {
			const auto letter = std::max(
				qGreen(white[x]) - qGreen(black[x]),
				0);
			const auto rest = std::max(qAlpha(black[x]) - letter, 0);
			white[x] = qRgba(letter, letter, letter, letter);
			black[x] = qRgba(
				std::min(qRed(black[x]), rest),
				std::min(qGreen(black[x]), rest),
				std::min(qBlue(black[x]), rest),
				rest);
			if (rest > 8) {
				result.hasOther = true;
			}
		}
	}
	return result;
}

struct SignedData {
	QByteArray data;
	crl::time received = 0;
	std::vector<Fn<void(QByteArray)>> waiting;
};

[[nodiscard]] base::flat_map<uint64, SignedData> &SignedDataMap() {
	static auto result = base::flat_map<uint64, SignedData>();
	return result;
}

[[nodiscard]] QByteArray ExtractSignedData(const QString &url) {
	// Our server puts it in the query, Telegram puts it in the fragment.
	const auto prefix = u"tgWebAppData="_q;
	const auto found = url.indexOf(prefix);
	if (found < 0) {
		return QByteArray();
	}
	const auto from = found + prefix.size();
	auto till = from;
	while (till < url.size() && url[till] != '&' && url[till] != '#') {
		++till;
	}
	return QByteArray::fromPercentEncoding(
		url.mid(from, till - from).toLatin1());
}

void WithSignedData(
		not_null<Main::Session*> session,
		Fn<void(QByteArray)> done) {
	const auto id = session->uniqueId();
	auto &entry = SignedDataMap()[id];
	if (!entry.data.isEmpty()
		&& (crl::now() - entry.received < kSignedDataLifetime)) {
		done(entry.data);
		return;
	}
	entry.waiting.push_back(std::move(done));
	if (entry.waiting.size() > 1) {
		return;
	}
	const auto finish = [=](QByteArray data) {
		auto &entry = SignedDataMap()[id];
		entry.data = data;
		entry.received = crl::now();
		for (const auto &callback : base::take(entry.waiting)) {
			callback(data);
		}
	};
	const auto weak = base::make_weak(session);
	session->lifetime().add([=] {
		SignedDataMap().remove(id);
	});
	session->api().request(MTPcontacts_ResolveUsername(
		MTP_flags(0),
		MTP_string(kServiceBot),
		MTP_string()
	)).done([=](const MTPcontacts_ResolvedPeer &result) {
		const auto strong = weak.get();
		if (!strong) {
			return;
		}
		const auto &data = result.data();
		strong->data().processUsers(data.vusers());
		strong->data().processChats(data.vchats());
		const auto peerId = peerFromMTP(data.vpeer());
		const auto bot = peerIsUser(peerId)
			? strong->data().userLoaded(peerToUser(peerId))
			: nullptr;
		if (!bot) {
			finish(QByteArray());
			return;
		}
		using Flag = MTPmessages_RequestWebView::Flag;
		strong->api().request(MTPmessages_RequestWebView(
			MTP_flags(Flag::f_url | Flag::f_from_bot_menu),
			bot->input(),
			bot->inputUser(),
			MTP_string(ServiceHosts().back() + kServicePath),
			MTPstring(), // start_param
			MTPDataJSON(), // theme_params
			MTP_string("tdesktop"),
			MTPInputReplyTo(),
			MTP_inputPeerEmpty()
		)).done([=](const MTPWebViewResult &result) {
			finish(ExtractSignedData(qs(result.data().vurl())));
		}).fail([=] {
			finish(QByteArray());
		}).send();
	}).fail([=] {
		finish(QByteArray());
	}).send();
}

void SendSigned(
		not_null<Main::Session*> session,
		ServiceRequest request,
		ServiceDone done) {
	const auto id = session->uniqueId();
	WithSignedData(session, [=](QByteArray data) {
		if (data.isEmpty()) {
			done(QByteArray(), 0);
			return;
		}
		auto copy = request;
		copy.signedData = data;
		SendRequest(std::move(copy), 0, [=](QByteArray body, int code) {
			if (code == 401 || code == 403) {
				// Ask for a new signature next time.
				const auto i = SignedDataMap().find(id);
				if (i != end(SignedDataMap())) {
					i->second.data = QByteArray();
				}
			}
			done(body, code);
		});
	});
}

} // namespace

const PlusLook *PlusFor(PeerData *peer) {
	return (peer && peer->isUser())
		? Plus::Instance().look(peerToUser(peer->id).bare)
		: nullptr;
}

const std::vector<PlusFrame> &PlusFrames() {
	return Plus::Instance().frames();
}

rpl::producer<> PlusChanges() {
	return Plus::Instance().changes();
}

rpl::producer<bool> PlusValue(not_null<PeerData*> peer) {
	return rpl::single(rpl::empty) | rpl::then(
		PlusChanges()
	) | rpl::map([=] {
		return PlusFor(peer) != nullptr;
	}) | rpl::distinct_until_changed();
}

void PlusRefresh() {
	Plus::Instance().refresh();
}

PaintScope::PaintScope(not_null<QWidget*> widget)
: _was(std::exchange(PaintWidget, widget.get())) {
}

PaintScope::~PaintScope() {
	PaintWidget = _was;
}

void PaintFrame(
		QPainter &p,
		const QString &frameId,
		QRect userpic,
		QRectF exclude) {
	if (frameId.isEmpty()
		|| userpic.width() < style::ConvertScale(kMinUserpicSize)) {
		return;
	}
	auto &plus = Plus::Instance();
	const auto &frames = plus.frames();
	const auto i = ranges::find(frames, frameId, &PlusFrame::id);
	if (i == end(frames)) {
		return;
	}
	const auto ratio = style::DevicePixelRatio();
	const auto side = int(base::SafeRound(userpic.width() * kFrameScale));
	const auto target = QRect(
		userpic.x() + (userpic.width() - side) / 2,
		userpic.y() + (userpic.height() - side) / 2,
		side,
		side);
	const auto name = (side * ratio > 160) ? i->src : i->smallSrc;
	const auto sheet = plus.image(name);
	if (sheet.isNull()) {
		if (plus.loading(name)) {
			RequestRepaint(p, target);
		}
		return;
	}
	const auto animated = Animated() && (i->count > 1) && (i->fps > 0.);
	const auto index = animated
		? int(int64(crl::now() * i->fps / 1000.) % i->count)
		: 0;
	const auto width = sheet.width() / i->cols;
	const auto height = sheet.height() / i->rows;
	auto step = sheet.copy(
		(index % i->cols) * width,
		(index / i->cols) * height,
		width,
		height
	).scaled(
		QSize(side, side) * ratio,
		Qt::IgnoreAspectRatio,
		Qt::SmoothTransformation);
	step.setDevicePixelRatio(ratio);
	if (!exclude.isEmpty()) {
		auto q = QPainter(&step);
		q.setRenderHint(QPainter::Antialiasing);
		q.setCompositionMode(QPainter::CompositionMode_Clear);
		q.setPen(Qt::NoPen);
		q.setBrush(Qt::black);
		q.drawEllipse(exclude.translated(-target.topLeft()));
	}
	p.drawImage(target.topLeft(), step);
	if (animated) {
		RequestRepaint(p, target);
	}
}

void PaintFrameFor(
		QPainter &p,
		PeerData *peer,
		QRect userpic,
		QRectF exclude) {
	if (const auto look = PlusFor(peer)) {
		PaintFrame(p, look->frameId, userpic, exclude);
	}
}

void PaintColoredName(
		QPainter &p,
		const PlusLook &look,
		QRect rect,
		const QString &key,
		Fn<void(Painter&)> paint) {
	if (rect.isEmpty()) {
		return;
	}
	static auto masks = base::flat_map<QString, NameMask>();
	const auto ratio = style::DevicePixelRatio();
	const QString full = u"%1x%2x%3:"_q
		.arg(rect.width())
		.arg(rect.height())
		.arg(ratio) + key;
	auto i = masks.find(full);
	if (i == end(masks)) {
		if (masks.size() >= kNameMasksLimit) {
			masks.clear();
		}
		i = masks.emplace(full, PrepareNameMask(rect, paint)).first;
	}
	const auto animated = Animated();
	const auto now = animated ? crl::now() : crl::time(0);
	const auto width = float64(rect.width());

	auto frame = i->second.letters;
	auto q = QPainter(&frame);
	q.setCompositionMode(QPainter::CompositionMode_SourceIn);
	const auto shift = (now % kNamePeriod) / float64(kNamePeriod);
	const auto from = -width + shift * width;
	auto gradient = QLinearGradient(from, 0., from + 2 * width, 0.);
	gradient.setStops({
		{ 0., look.first },
		{ 0.25, look.second },
		{ 0.5, look.first },
		{ 0.75, look.second },
		{ 1., look.first },
	});
	const auto inner = QRect(QPoint(), rect.size());
	q.fillRect(inner, gradient);
	const auto glint = (now % kGlintPeriod) / float64(kGlintPeriod);
	if (animated && glint < kGlintPart) {
		const auto band = float64(style::ConvertScale(40));
		const auto left = -band + (width + 2 * band) * (glint / kGlintPart);
		auto light = QLinearGradient(left, 0., left + band, band * 0.3);
		light.setStops({
			{ 0., QColor(255, 255, 255, 0) },
			{ 0.5, QColor(255, 255, 255, 191) },
			{ 1., QColor(255, 255, 255, 0) },
		});
		q.setCompositionMode(QPainter::CompositionMode_SourceAtop);
		q.fillRect(inner, light);
	}
	q.end();
	p.drawImage(rect.topLeft(), frame);
	if (i->second.hasOther) {
		p.drawImage(rect.topLeft(), i->second.other);
	}
	if (animated) {
		RequestRepaint(p, rect);
	}
}

bool PaintNameFor(
		QPainter &p,
		PeerData *peer,
		QRect rect,
		const QString &text,
		Fn<void(Painter&)> paint) {
	const auto look = PlusFor(peer);
	if (!look || !look->colored || rect.isEmpty()) {
		return false;
	}
	const QString key = QString::number(peer->id.value)
		+ ':'
		+ text;
	PaintColoredName(p, *look, rect, key, std::move(paint));
	return true;
}

void AddNameOverlay(
		not_null<Ui::RpWidget*> parent,
		not_null<Ui::FlatLabel*> label,
		not_null<PeerData*> peer,
		bool manageColor) {
	const auto overlay = Ui::CreateChild<Ui::RpWidget>(parent.get());
	overlay->setAttribute(Qt::WA_TransparentForMouseEvents);
	label->geometryValue() | rpl::on_next([=](QRect geometry) {
		overlay->setGeometry(geometry);
	}, overlay->lifetime());
	label->shownValue() | rpl::on_next([=](bool shown) {
		overlay->setVisible(shown);
	}, overlay->lifetime());

	struct State {
		Ui::Text::String text;
		QString name;
	};
	const auto state = overlay->lifetime().make_state<State>();
	const auto &st = label->st().style;
	overlay->paintRequest() | rpl::on_next([=, &st] {
		const auto look = PlusFor(peer);
		if (!look || !look->colored) {
			return;
		}
		const auto name = peer->name();
		if (state->text.isEmpty() || state->name != name) {
			state->name = name;
			state->text.setText(st, name, Ui::NameTextOptions());
		}
		auto p = QPainter(overlay);
		const auto scope = PaintScope(overlay);
		const auto width = std::min(
			state->text.maxWidth(),
			overlay->width());
		PaintNameFor(
			p,
			peer,
			QRect(0, 0, width, overlay->height()),
			name,
			[&](Painter &q) {
				state->text.draw(q, {
					.availableWidth = width,
					.elisionLines = 1,
				});
			});
	}, overlay->lifetime());
	if (manageColor) {
		rpl::single(rpl::empty) | rpl::then(
			PlusChanges()
		) | rpl::on_next([=] {
			const auto look = PlusFor(peer);
			label->setTextColorOverride((look && look->colored)
				? std::make_optional(QColor(0, 0, 0, 0))
				: std::nullopt);
		}, overlay->lifetime());
	}
}

void AddFrameOverlay(
		not_null<Ui::RpWidget*> parent,
		not_null<Ui::RpWidget*> userpic,
		not_null<PeerData*> peer) {
	const auto overlay = Ui::CreateChild<Ui::RpWidget>(parent.get());
	overlay->setAttribute(Qt::WA_TransparentForMouseEvents);
	const auto margin = [](int size) {
		return int(std::ceil(size * (kFrameScale - 1.) / 2.)) + 1;
	};
	userpic->geometryValue() | rpl::on_next([=](QRect geometry) {
		const auto add = margin(geometry.width());
		overlay->setGeometry(
			geometry.marginsAdded({ add, add, add, add }));
	}, overlay->lifetime());
	userpic->shownValue() | rpl::on_next([=](bool shown) {
		overlay->setVisible(shown);
	}, overlay->lifetime());
	overlay->paintRequest() | rpl::on_next([=] {
		auto p = QPainter(overlay);
		const auto scope = PaintScope(overlay);
		PaintFrameFor(
			p,
			peer,
			userpic->geometry().translated(-overlay->pos()));
	}, overlay->lifetime());
}

void PaintBadge(QPainter &p, QRect rect) {
	static auto cache = base::flat_map<int, QImage>();
	const auto ratio = style::DevicePixelRatio();
	const auto side = std::min(rect.width(), rect.height());
	if (side <= 0) {
		return;
	}
	const auto key = side * 16 + ratio;
	auto i = cache.find(key);
	if (i == end(cache)) {
		static const auto original = QImage(
			u":/gui/art/mechagram_plus.png"_q);
		auto image = original.scaled(
			QSize(side, side) * ratio,
			Qt::KeepAspectRatio,
			Qt::SmoothTransformation);
		image.setDevicePixelRatio(ratio);
		i = cache.emplace(key, std::move(image)).first;
	}
	p.drawImage(
		QPoint(
			rect.x() + (rect.width() - side) / 2,
			rect.y() + (rect.height() - side) / 2),
		i->second);
}

void ShowPlusInfo(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer) {
	ShowPlusInfoBox(controller, peer->name());
}

void ServiceGet(const QString &path, ServiceDone done) {
	SendRequest({ .path = path }, 0, std::move(done));
}

void SignedGet(
		not_null<Main::Session*> session,
		const QString &path,
		ServiceDone done) {
	SendSigned(session, { .path = path }, std::move(done));
}

void SignedPost(
		not_null<Main::Session*> session,
		const QString &path,
		const QByteArray &contentType,
		const QByteArray &body,
		ServiceDone done) {
	SendSigned(session, {
		.path = path,
		.contentType = contentType,
		.body = body,
		.post = true,
	}, std::move(done));
}

QString ServiceMessage(const QByteArray &body, const QString &fallback) {
	const auto message = QJsonDocument::fromJson(
		body
	).object().value(u"message"_q).toString();
	return message.isEmpty() ? fallback : message;
}

} // namespace Mechagram
