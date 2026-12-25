/*
This file is part of Mechagram Desktop, based on Telegram Desktop.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "mechagram/mechagram_banner.h"

#include "base/algorithm.h"
#include "core/file_utilities.h"
#include "data/data_channel.h"
#include "data/data_peer.h"
#include "data/data_peer_id.h"
#include "lang/lang_keys.h"
#include "main/main_session.h"
#include "mainwidget.h"
#include "mechagram/mechagram_plus.h"
#include "settings.h"
#include "ui/boxes/confirm_box.h"
#include "ui/image/image_prepare.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/continuous_sliders.h"
#include "ui/widgets/labels.h"
#include "window/window_session_controller.h"
#include "styles/style_boxes.h"
#include "styles/style_layers.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"

#include <QtCore/QBuffer>
#include <QtCore/QDir>
#include <QtCore/QFile>
#include <QtGui/QMouseEvent>

namespace Mechagram {
namespace {

constexpr auto kAskPeriod = 60 * crl::time(1000);
constexpr auto kSavedWidth = 1080;
constexpr auto kSavedQuality = 88;
constexpr auto kSourceSide = 2560;
constexpr auto kMinSize = 0.4;
constexpr auto kMaxSize = 4.;
constexpr auto kMaxDim = 0.8;

struct Entry {
	std::optional<Banner> banner;
	crl::time asked = 0;
	bool asking = false;
	bool cacheRead = false;
};

[[nodiscard]] base::flat_map<QString, Entry> &Entries() {
	static auto result = base::flat_map<QString, Entry>();
	return result;
}

[[nodiscard]] rpl::event_stream<QString> &Changes() {
	static const auto result = new rpl::event_stream<QString>();
	return *result;
}

// "u<id>" for a user, "c<id>" for a channel or a supergroup.
[[nodiscard]] QString Key(not_null<PeerData*> peer) {
	return peer->isUser()
		? ('u' + QString::number(peerToUser(peer->id).bare))
		: peer->isChannel()
		? ('c' + QString::number(peerToChannel(peer->id).bare))
		: QString();
}

[[nodiscard]] QString CachePath(const QString &key) {
	return cWorkingDir() + u"tdata/mechagram/"_q + key + u".jpg"_q;
}

[[nodiscard]] Banner Prepare(QImage image) {
	auto result = Banner{
		.image = std::move(image).convertToFormat(
			QImage::Format_ARGB32_Premultiplied),
	};
	const auto side = 16;
	const auto tiny = result.image.scaled(
		QSize(side, side),
		Qt::IgnoreAspectRatio,
		Qt::SmoothTransformation);
	const auto average = [&](int from, int till) {
		auto r = 0;
		auto g = 0;
		auto b = 0;
		for (auto y = from; y != till; ++y) {
			for (auto x = 0; x != side; ++x) {
				const auto color = tiny.pixel(x, y);
				r += qRed(color);
				g += qGreen(color);
				b += qBlue(color);
			}
		}
		const auto count = (till - from) * side;
		return QColor(r / count, g / count, b / count);
	};
	const auto luminance = [](QColor color) {
		return 0.299 * color.redF()
			+ 0.587 * color.greenF()
			+ 0.114 * color.blueF();
	};
	const auto top = average(0, side / 2);
	const auto bottom = average(side / 2, side);
	const auto k = std::min(0.3 / std::max(luminance(top), 0.01), 1.);
	result.edge = QColor(
		int(top.red() * k),
		int(top.green() * k),
		int(top.blue() * k));
	result.scrim = 0.1 + 0.4 * luminance(bottom);
	return result;
}

void Store(const QString &key, const QByteArray &content) {
	auto image = content.isEmpty()
		? QImage()
		: QImage::fromData(content);
	auto &entry = Entries()[key];
	const auto had = entry.banner.has_value();
	if (image.isNull()) {
		entry.banner = std::nullopt;
		QFile::remove(CachePath(key));
		if (had) {
			Changes().fire_copy(key);
		}
		return;
	}
	auto was = QFile(CachePath(key));
	if (had && was.open(QIODevice::ReadOnly) && was.readAll() == content) {
		return;
	}
	was.close();
	QDir().mkpath(cWorkingDir() + u"tdata/mechagram"_q);
	auto file = QFile(CachePath(key));
	if (file.open(QIODevice::WriteOnly)) {
		file.write(content);
	}
	entry.banner = Prepare(std::move(image));
	Changes().fire_copy(key);
}

void Ask(const QString &key) {
	auto &entry = Entries()[key];
	const auto now = crl::now();
	if (entry.asking || (entry.asked && now - entry.asked < kAskPeriod)) {
		return;
	}
	entry.asking = true;
	entry.asked = now;
	ServiceGet(u"api/banner/"_q + key + u".jpg"_q, [=](
			QByteArray body,
			int code) {
		Entries()[key].asking = false;
		if (code == 200) {
			Store(key, body);
		} else if (code == 404) {
			Store(key, QByteArray());
		}
	});
}

// The banner while it is being adjusted: the picture is moved with the
// mouse and resized with the wheel or the slider.
class Adjust final : public Ui::RpWidget {
public:
	Adjust(QWidget *parent, QImage image);

	void setSize(float64 size);
	void setDim(float64 dim);
	[[nodiscard]] rpl::producer<float64> sizeValue() const {
		return _size.value();
	}
	[[nodiscard]] QByteArray result() const;

protected:
	int resizeGetHeight(int newWidth) override;
	void paintEvent(QPaintEvent *e) override;
	void mousePressEvent(QMouseEvent *e) override;
	void mouseMoveEvent(QMouseEvent *e) override;
	void mouseReleaseEvent(QMouseEvent *e) override;
	void wheelEvent(QWheelEvent *e) override;

private:
	void paintAll(QPainter &p, QSizeF outer) const;
	void clampCenter();

	const QImage _image;
	QImage _blurred;

	rpl::variable<float64> _size = 1.; // One covers the whole banner.
	float64 _dim = 0.;

	// The center of the picture, in the widths of the banner.
	QPointF _center = QPointF(0.5, kBannerAspect / 2.);

	std::optional<QPoint> _dragFrom;
	QPointF _dragCenter;

};

Adjust::Adjust(QWidget *parent, QImage image)
: RpWidget(parent)
, _image(std::move(image).convertToFormat(QImage::Format_RGB32)) {
	// Fills the room around a picture made smaller than the banner.
	_blurred = _image.scaled(
		QSize(12, 12),
		Qt::KeepAspectRatioByExpanding,
		Qt::SmoothTransformation
	).scaled(
		QSize(240, 240),
		Qt::KeepAspectRatioByExpanding,
		Qt::SmoothTransformation);
	setCursor(style::cur_sizeall);
}

int Adjust::resizeGetHeight(int newWidth) {
	return int(base::SafeRound(newWidth * kBannerAspect));
}

void Adjust::setSize(float64 size) {
	_size = std::clamp(size, kMinSize, kMaxSize);
	clampCenter();
	update();
}

void Adjust::setDim(float64 dim) {
	_dim = std::clamp(dim, 0., kMaxDim);
	update();
}

void Adjust::clampCenter() {
	_center = QPointF(
		std::clamp(_center.x(), 0., 1.),
		std::clamp(_center.y(), 0., kBannerAspect));
	const auto aspect = _image.height() / float64(_image.width());
	const auto cover = std::max(1., kBannerAspect / aspect);
	const auto width = cover * _size.current();
	const auto height = width * aspect;
	// A picture that covers the banner leaves no empty room.
	if (width >= 1.) {
		_center.setX(
			std::clamp(_center.x(), 1. - width / 2., width / 2.));
	}
	if (height >= kBannerAspect) {
		_center.setY(std::clamp(
			_center.y(),
			kBannerAspect - height / 2.,
			height / 2.));
	}
}

void Adjust::paintAll(QPainter &p, QSizeF outer) const {
	auto hq = PainterHighQualityEnabler(p);
	const auto full = QRectF(QPointF(), outer);
	const auto place = [&](const QImage &image, float64 width, QPointF at) {
		const auto height = width * image.height() / image.width();
		return QRectF(
			at.x() - width / 2.,
			at.y() - height / 2.,
			width,
			height);
	};
	const auto aspect = _image.height() / float64(_image.width());
	const auto cover = std::max(1., kBannerAspect / aspect) * outer.width();
	p.drawImage(place(_blurred, cover, full.center()), _blurred);
	p.drawImage(
		place(_image, cover * _size.current(), _center * outer.width()),
		_image);
	if (_dim > 0.) {
		auto color = QColor(0, 0, 0);
		color.setAlphaF(_dim);
		p.fillRect(full, color);
	}
}

QByteArray Adjust::result() const {
	const auto size = QSize(kSavedWidth, int(kSavedWidth * kBannerAspect));
	auto image = QImage(size, QImage::Format_RGB32);
	image.fill(Qt::black);
	auto p = QPainter(&image);
	paintAll(p, QSizeF(size));
	p.end();
	auto bytes = QByteArray();
	auto buffer = QBuffer(&bytes);
	image.save(&buffer, "JPG", kSavedQuality);
	return bytes;
}

void Adjust::paintEvent(QPaintEvent *e) {
	auto p = QPainter(this);
	p.setClipRect(rect());
	paintAll(p, QSizeF(size()));
}

void Adjust::mousePressEvent(QMouseEvent *e) {
	if (e->button() == Qt::LeftButton) {
		_dragFrom = e->globalPos();
		_dragCenter = _center;
	}
}

void Adjust::mouseMoveEvent(QMouseEvent *e) {
	if (_dragFrom && width() > 0) {
		const auto shift = QPointF(e->globalPos() - *_dragFrom);
		_center = _dragCenter + shift / width();
		clampCenter();
		update();
	}
}

void Adjust::mouseReleaseEvent(QMouseEvent *e) {
	_dragFrom = std::nullopt;
}

void Adjust::wheelEvent(QWheelEvent *e) {
	const auto delta = e->angleDelta().y();
	if (delta) {
		setSize(_size.current() * std::pow(1.1, delta / 120.));
	}
	e->accept();
}

void Send(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer,
		QByteArray picture,
		Fn<void(bool)> done) {
	const auto key = Key(peer);
	const auto show = controller->uiShow();
	const auto channel = peer->isChannel()
		? (u"?channel="_q + QString::number(peerToChannel(peer->id).bare))
		: QString();
	SignedPost(
		&peer->session(),
		(picture.isEmpty()
			? u"api/beta/banner/delete"_q
			: u"api/beta/banner"_q) + channel,
		"image/jpeg",
		picture,
		[=](QByteArray body, int code) {
			if (code == 200) {
				Store(key, picture);
				show->showToast(picture.isEmpty()
					? u"Баннер удалён."_q
					: u"Баннер установлен."_q);
			} else {
				show->showToast(ServiceMessage(
					body,
					u"Нет связи. Попробуйте ещё раз."_q));
			}
			done(code == 200);
		});
}

void AdjustBox(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer,
		QImage image) {
	box->setTitle(rpl::single(u"Вид баннера"_q));
	box->setWidth(st::boxWideWidth);

	const auto adjust = box->addRow(
		object_ptr<Adjust>(box, std::move(image)));
	box->addRow(
		object_ptr<Ui::FlatLabel>(
			box,
			u"Двигайте картинку мышкой. На компьютере шапка ниже, поэтому видна верхняя часть."_q,
			st::boxDividerLabel),
		st::boxRowPadding + QMargins(0, st::boxLittleSkip, 0, 0));

	const auto addSlider = [&](const QString &title) {
		box->addRow(
			object_ptr<Ui::FlatLabel>(box, title, st::boxLabel),
			st::boxRowPadding + QMargins(0, st::boxLittleSkip, 0, 0));
		const auto slider = box->addRow(
			object_ptr<Ui::MediaSlider>(box, st::settingsScale),
			st::boxRowPadding + QMargins(0, st::boxLittleSkip, 0, 0));
		slider->resize(slider->width(), st::settingsScale.seekSize.height());
		slider->setAlwaysDisplayMarker(true);
		return slider;
	};
	const auto sizeLog = std::log(kMaxSize / kMinSize);
	const auto size = addSlider(u"Размер"_q);
	size->setMoveByWheel(false);
	size->setChangeProgressCallback([=](float64 value) {
		adjust->setSize(kMinSize * std::exp(value * sizeLog));
	});
	size->setChangeFinishedCallback([=](float64 value) {
		adjust->setSize(kMinSize * std::exp(value * sizeLog));
	});
	adjust->sizeValue() | rpl::on_next([=](float64 value) {
		size->setValue(std::log(value / kMinSize) / sizeLog);
	}, size->lifetime());

	const auto dim = addSlider(u"Затемнение"_q);
	dim->setMoveByWheel(false);
	dim->setValue(0.);
	dim->setChangeProgressCallback([=](float64 value) {
		adjust->setDim(value * kMaxDim);
	});
	dim->setChangeFinishedCallback([=](float64 value) {
		adjust->setDim(value * kMaxDim);
	});

	const auto sending = box->lifetime().make_state<bool>(false);
	box->addButton(rpl::single(u"Установить"_q), [=] {
		if (std::exchange(*sending, true)) {
			return;
		}
		const auto weak = base::make_weak(box);
		Send(controller, peer, adjust->result(), [=](bool success) {
			if (const auto strong = weak.get()) {
				*sending = false;
				if (success) {
					strong->closeBox();
				}
			}
		});
	});
	box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
}

void ChooseBannerPicture(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer) {
	const auto weak = base::make_weak(controller);
	FileDialog::GetOpenPath(
		controller->content().get(),
		u"Картинка для баннера"_q,
		FileDialog::ImagesFilter(),
		[=](FileDialog::OpenResult &&result) {
			const auto strong = weak.get();
			if (!strong
				|| (result.paths.isEmpty()
					&& result.remoteContent.isEmpty())) {
				return;
			}
			auto image = Images::Read({
				.path = (result.paths.isEmpty()
					? QString()
					: result.paths.front()),
				.content = result.remoteContent,
				.forceOpaque = true,
			}).image;
			if (image.isNull()) {
				strong->showToast(u"Не получилось открыть картинку."_q);
				return;
			}
			if (std::max(image.width(), image.height()) > kSourceSide) {
				image = image.scaled(
					QSize(kSourceSide, kSourceSide),
					Qt::KeepAspectRatio,
					Qt::SmoothTransformation);
			}
			strong->show(Box(
				AdjustBox,
				not_null{ strong },
				peer,
				std::move(image)));
		});
}

} // namespace

const Banner *BannerFor(not_null<PeerData*> peer) {
	const auto key = Key(peer);
	if (key.isEmpty()) {
		return nullptr;
	}
	{
		auto &entry = Entries()[key];
		if (!entry.cacheRead) {
			entry.cacheRead = true;
			auto file = QFile(CachePath(key));
			if (file.open(QIODevice::ReadOnly)) {
				auto image = QImage::fromData(file.readAll());
				if (!image.isNull()) {
					entry.banner = Prepare(std::move(image));
				}
			}
		}
	}
	Ask(key);
	const auto &banner = Entries()[key].banner;
	return banner ? &*banner : nullptr;
}

rpl::producer<> BannerChanges(not_null<PeerData*> peer) {
	const auto key = Key(peer);
	return Changes().events() | rpl::filter([=](const QString &changed) {
		return !key.isEmpty() && (changed == key);
	}) | rpl::to_empty;
}

void PaintBanner(QPainter &p, const Banner &banner, QSize size) {
	const auto &image = banner.image;
	if (image.isNull() || size.isEmpty()) {
		return;
	}
	auto hq = PainterHighQualityEnabler(p);
	const auto scale = std::max(
		size.width() / float64(image.width()),
		size.height() / float64(image.height()));
	const auto width = image.width() * scale;
	const auto height = image.height() * scale;
	const auto aspect = image.height() / float64(image.width());
	// A prepared picture keeps its top, an old one is centered.
	const auto prepared = std::abs(aspect - kBannerAspect) < 0.02;
	p.drawImage(
		QRectF(
			(size.width() - width) / 2.,
			prepared ? 0. : ((size.height() - height) / 2.),
			width,
			height),
		image);
	auto scrim = QLinearGradient(0., 0., 0., size.height());
	auto dark = QColor(0, 0, 0);
	dark.setAlphaF(std::clamp(banner.scrim, 0., 1.));
	scrim.setStops({
		{ 0.3, QColor(0, 0, 0, 0) },
		{ 0.75, dark },
	});
	p.fillRect(QRect(QPoint(), size), scrim);
}

bool CanChangeBanner(not_null<PeerData*> peer) {
	const auto channel = peer->asChannel();
	return peer->isSelf() || (channel && channel->canEditInformation());
}

void ShowBannerBox(
		not_null<Window::SessionController*> controller,
		not_null<PeerData*> peer) {
	if (!BannerFor(peer)) {
		ChooseBannerPicture(controller, peer);
		return;
	}
	const auto weak = base::make_weak(controller);
	controller->show(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(u"Баннер"_q));
		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			u"Картинка на всю шапку профиля."_q,
			st::boxLabel));
		const auto add = [&](const QString &text, Fn<void()> callback) {
			const auto button = box->verticalLayout()->add(
				object_ptr<Ui::SettingsButton>(
					box->verticalLayout(),
					rpl::single(text),
					st::settingsButtonNoIcon));
			button->setClickedCallback(std::move(callback));
		};
		add(u"Настроить вид"_q, [=] {
			const auto strong = weak.get();
			const auto banner = strong ? BannerFor(peer) : nullptr;
			if (!banner) {
				return;
			}
			auto image = banner->image;
			box->closeBox();
			strong->show(Box(
				AdjustBox,
				not_null{ strong },
				peer,
				std::move(image)));
		});
		add(u"Выбрать другую картинку"_q, [=] {
			box->closeBox();
			if (const auto strong = weak.get()) {
				ChooseBannerPicture(strong, peer);
			}
		});
		add(u"Удалить баннер"_q, [=] {
			box->closeBox();
			if (const auto strong = weak.get()) {
				Send(strong, peer, QByteArray(), [](bool) {});
			}
		});
		box->addButton(tr::lng_close(), [=] { box->closeBox(); });
	}));
}

} // namespace Mechagram
