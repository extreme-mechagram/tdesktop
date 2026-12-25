/*
This file is part of Mechagram Desktop, based on Telegram Desktop.

For license and copyright information please follow this link:
https://github.com/telegramdesktop/tdesktop/blob/master/LEGAL
*/
#include "mechagram/mechagram_boxes.h"

#include "apiwrap.h"
#include "base/algorithm.h"
#include "boxes/star_gift_resale_box.h"
#include "core/click_handler_types.h"
#include "data/components/credits.h"
#include "data/data_session.h"
#include "data/data_user.h"
#include "lang/lang_keys.h"
#include "lang/lang_tag.h"
#include "main/main_app_config.h"
#include "main/main_session.h"
#include "mechagram/mechagram_banner.h"
#include "mechagram/mechagram_plus.h"
#include "ui/boxes/confirm_box.h"
#include "ui/layers/generic_box.h"
#include "ui/painter.h"
#include "ui/text/text_utilities.h"
#include "ui/userpic_view.h"
#include "ui/vertical_list.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/color_editor.h"
#include "ui/widgets/fields/number_input.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"
#include "window/window_session_controller.h"
#include "styles/style_boxes.h"
#include "styles/style_credits.h"
#include "styles/style_layers.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"

#include <QtCore/QDateTime>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QLocale>
#include <QtGui/QMouseEvent>

namespace Mechagram {
namespace {

constexpr auto kPresets = std::array<std::pair<uint32, uint32>, 16>{ {
	{ 0xff5f6dU, 0xffc371U },
	{ 0xf857a6U, 0xff5858U },
	{ 0xff512fU, 0xdd2476U },
	{ 0xfc466bU, 0x3f5efbU },
	{ 0xb24592U, 0xf15f79U },
	{ 0x8a2be2U, 0xff6ec7U },
	{ 0x7f00ffU, 0xe100ffU },
	{ 0x654ea3U, 0xeaafc8U },
	{ 0x4776e6U, 0x8e54e9U },
	{ 0x2193b0U, 0x6dd5edU },
	{ 0x00c6ffU, 0x0072ffU },
	{ 0x43cea2U, 0x185a9dU },
	{ 0x11998eU, 0x38ef7dU },
	{ 0xa8e063U, 0x56ab2fU },
	{ 0xf7971eU, 0xffd200U },
	{ 0xd4af37U, 0xfff1a8U },
} };

[[nodiscard]] TextWithEntities Stars(int64 count) {
	return Ui::Text::IconEmoji(&st::starIconEmoji).append(
		Lang::FormatCountDecimal(count));
}

// Same squares in rows, one of them may be chosen.
class ChoiceGrid final : public Ui::RpWidget {
public:
	using Paint = Fn<void(Painter &p, QRect cell, int index)>;

	ChoiceGrid(
		QWidget *parent,
		QSize cell,
		int count,
		Paint paint,
		Fn<void(int)> chosen)
	: RpWidget(parent)
	, _cell(cell)
	, _count(count)
	, _paint(std::move(paint))
	, _chosen(std::move(chosen)) {
		setCursor(style::cur_pointer);
	}

protected:
	int resizeGetHeight(int newWidth) override {
		_columns = std::max(newWidth / _cell.width(), 1);
		return ((_count + _columns - 1) / _columns) * _cell.height();
	}

	void paintEvent(QPaintEvent *e) override {
		auto p = Painter(this);
		const auto scope = PaintScope(this);
		for (auto i = 0; i != _count; ++i) {
			const auto cell = cellRect(i);
			if (cell.intersects(e->rect())) {
				_paint(p, cell, i);
			}
		}
	}

	void mousePressEvent(QMouseEvent *e) override {
		_pressed = (e->button() == Qt::LeftButton) ? indexAt(e->pos()) : -1;
	}

	void mouseReleaseEvent(QMouseEvent *e) override {
		const auto pressed = std::exchange(_pressed, -1);
		if (pressed >= 0 && indexAt(e->pos()) == pressed) {
			const auto chosen = _chosen;
			chosen(pressed);
		}
	}

private:
	[[nodiscard]] QRect cellRect(int index) const {
		const auto left = (width() - _columns * _cell.width()) / 2;
		return QRect(
			QPoint(
				left + (index % _columns) * _cell.width(),
				(index / _columns) * _cell.height()),
			_cell);
	}
	[[nodiscard]] int indexAt(QPoint point) const {
		for (auto i = 0; i != _count; ++i) {
			if (cellRect(i).contains(point)) {
				return i;
			}
		}
		return -1;
	}

	const QSize _cell;
	const int _count = 0;
	const Paint _paint;
	const Fn<void(int)> _chosen;
	int _columns = 1;
	int _pressed = -1;

};

struct PlusState {
	PlusLook look;
	PlusLook saved;
	Ui::PeerUserpicView userpic;
	QString buy;
	int64 expires = 0;
	int price = 199;
	int stars = 50;
	bool active = false;
	bool onSale = false;
	bool loaded = false;
	bool sending = false;
	rpl::event_stream<> changes;
};

[[nodiscard]] bool SameLook(const PlusLook &a, const PlusLook &b) {
	return (a.frameId == b.frameId)
		&& (a.colored == b.colored)
		&& (!a.colored || (a.first == b.first && a.second == b.second));
}

void PaintGradientCircle(
		QPainter &p,
		QRect circle,
		QColor first,
		QColor second) {
	auto hq = PainterHighQualityEnabler(p);
	auto gradient = QLinearGradient(circle.topLeft(), circle.bottomRight());
	gradient.setStops({ { 0., first }, { 1., second } });
	p.setPen(Qt::NoPen);
	p.setBrush(gradient);
	p.drawEllipse(circle);
}

void PaintRing(QPainter &p, QRect circle) {
	auto hq = PainterHighQualityEnabler(p);
	auto pen = st::windowBgActive->p;
	pen.setWidth(st::lineWidth * 2);
	p.setPen(pen);
	p.setBrush(Qt::NoBrush);
	const auto skip = st::lineWidth * 3;
	p.drawEllipse(circle.marginsAdded({ skip, skip, skip, skip }));
}

void ChooseColor(
		std::shared_ptr<Ui::Show> show,
		const QString &title,
		QColor current,
		Fn<void(QColor)> done) {
	show->show(Box([=](not_null<Ui::GenericBox*> box) {
		const auto editor = box->addRow(object_ptr<Ui::ColorEditor>(
			box,
			Ui::ColorEditor::Mode::HSL,
			current));
		const auto save = [=] {
			const auto color = editor->color();
			const auto callback = done;
			box->closeBox();
			callback(color);
		};
		editor->submitRequests(
		) | rpl::on_next(save, editor->lifetime());
		box->setFocusCallback([=] {
			editor->setInnerFocus();
		});
		box->addButton(tr::lng_settings_save(), save);
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
		box->setTitle(rpl::single(title));
		box->setWidth(editor->width());
	}));
}

void PlusBox(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> controller) {
	const auto session = &controller->session();
	const auto user = session->user();
	const auto show = controller->uiShow();
	const auto state = box->lifetime().make_state<PlusState>();
	if (const auto look = PlusFor(user)) {
		state->look = state->saved = *look;
	}

	box->setTitle(rpl::single(u"Mechagram Premium"_q));
	box->setWidth(st::boxWideWidth);

	const auto content = box->verticalLayout();
	const auto photo = style::ConvertScale(90);
	const auto nameFont = st::boxTitle.style.font;
	const auto preview = content->add(object_ptr<Ui::RpWidget>(content));
	preview->resize(
		preview->width(),
		style::ConvertScale(30) + photo + style::ConvertScale(66));
	preview->paintRequest() | rpl::on_next([=] {
		auto p = Painter(preview);
		const auto scope = PaintScope(preview);
		const auto userpic = QRect(
			(preview->width() - photo) / 2,
			style::ConvertScale(18),
			photo,
			photo);
		user->paintUserpicLeft(
			p,
			state->userpic,
			userpic.x(),
			userpic.y(),
			preview->width(),
			photo);
		PaintFrame(p, state->look.frameId, userpic);

		const auto badge = nameFont->height;
		const auto skip = st::boxLittleSkip;
		const auto available = preview->width()
			- 2 * st::boxRowPadding.left()
			- badge
			- skip;
		const auto name = nameFont->elided(user->name(), available);
		const auto nameWidth = nameFont->width(name);
		const auto rect = QRect(
			(preview->width() - nameWidth - skip - badge) / 2,
			userpic.y() + photo + style::ConvertScale(28),
			nameWidth,
			nameFont->height);
		const auto paint = [&](Painter &q) {
			q.setFont(nameFont);
			q.drawText(rect.x(), rect.y() + nameFont->ascent, name);
		};
		if (state->look.colored) {
			PaintColoredName(p, state->look, rect, u"box:"_q + name, paint);
		} else {
			p.setPen(st::windowBoldFg);
			paint(p);
		}
		PaintBadge(
			p,
			QRect(rect.x() + nameWidth + skip, rect.y(), badge, badge));
	}, preview->lifetime());

	const auto status = box->addRow(
		object_ptr<Ui::FlatLabel>(
			box,
			u"Загрузка…"_q,
			st::boxLabel),
		style::al_top);
	status->setTryMakeSimilarLines(true);
	const auto buyWrap = box->addRow(
		object_ptr<Ui::SlideWrap<Ui::RoundButton>>(
			box,
			object_ptr<Ui::RoundButton>(
				box,
				rpl::single(QString()),
				st::defaultActiveButton),
			QMargins(0, st::boxLittleSkip, 0, 0)));
	const auto buy = buyWrap->entity();
	buy->setTextTransform(Ui::RoundButtonTextTransform::NoTransform);
	buy->setFullWidth(st::boxWideWidth
		- st::boxRowPadding.left()
		- st::boxRowPadding.right());
	buyWrap->toggle(false, anim::type::instant);
	buy->setClickedCallback([=] {
		const auto link = state->buy;
		box->closeBox();
		UrlClickHandler::Open(link);
	});

	const auto changed = [=] {
		state->changes.fire({});
		preview->update();
	};

	Ui::AddSkip(content);
	Ui::AddSubsectionTitle(content, rpl::single(u"Рамка аватара"_q));
	const auto frames = box->lifetime().make_state<std::vector<PlusFrame>>(
		PlusFrames());
	const auto cell = QSize(
		style::ConvertScale(80),
		style::ConvertScale(100));
	const auto framesGrid = box->addRow(object_ptr<ChoiceGrid>(
		box,
		cell,
		int(frames->size()) + 1,
		[=](Painter &p, QRect cell, int index) {
			const auto size = style::ConvertScale(50);
			const auto userpic = QRect(
				cell.x() + (cell.width() - size) / 2,
				cell.y() + style::ConvertScale(14),
				size,
				size);
			const auto id = index ? (*frames)[index - 1].id : QString();
			user->paintUserpicLeft(
				p,
				state->userpic,
				userpic.x(),
				userpic.y(),
				2 * userpic.x() + size,
				size);
			PaintFrame(p, id, userpic);
			const auto selected = (state->look.frameId == id);
			p.setFont(st::normalFont);
			p.setPen(selected ? st::windowActiveTextFg : st::windowSubTextFg);
			p.drawText(
				QRect(
					cell.x(),
					cell.y() + cell.height() - st::normalFont->height
						- style::ConvertScale(4),
					cell.width(),
					st::normalFont->height),
				st::normalFont->elided(
					index ? (*frames)[index - 1].title : u"Без рамки"_q,
					cell.width() - st::boxLittleSkip),
				style::al_top);
		},
		[=](int index) {
			state->look.frameId = index
				? (*frames)[index - 1].id
				: QString();
			changed();
		}));

	Ui::AddSkip(content);
	Ui::AddSubsectionTitle(content, rpl::single(u"Цвет имени"_q));
	const auto presets = int(kPresets.size());
	const auto presetIndex = [=] {
		if (!state->look.colored) {
			return 0;
		}
		for (auto i = 0; i != presets; ++i) {
			if (state->look.first == QColor(QRgb(kPresets[i].first))
				&& state->look.second == QColor(QRgb(kPresets[i].second))) {
				return i + 1;
			}
		}
		return presets + 1;
	};
	const auto colorsGrid = box->addRow(object_ptr<ChoiceGrid>(
		box,
		QSize(style::ConvertScale(50), style::ConvertScale(50)),
		presets + 2,
		[=](Painter &p, QRect cell, int index) {
			const auto size = style::ConvertScale(34);
			const auto circle = QRect(
				cell.x() + (cell.width() - size) / 2,
				cell.y() + (cell.height() - size) / 2,
				size,
				size);
			const auto selected = (presetIndex() == index);
			if (!index) {
				PaintGradientCircle(
					p,
					circle,
					st::windowBgOver->c,
					st::windowBgOver->c);
				p.setFont(st::semiboldFont);
				p.setPen(st::windowSubTextFg);
				p.drawText(circle, u"Нет"_q, style::al_center);
			} else if (index <= presets) {
				PaintGradientCircle(
					p,
					circle,
					QColor(QRgb(kPresets[index - 1].first)),
					QColor(QRgb(kPresets[index - 1].second)));
			} else {
				PaintGradientCircle(
					p,
					circle,
					selected ? state->look.first : st::windowBgOver->c,
					selected ? state->look.second : st::windowBgOver->c);
				p.setFont(st::semiboldFont);
				p.setPen(selected ? st::windowFgActive : st::windowBoldFg);
				p.drawText(circle, u"Свой"_q, style::al_center);
			}
			if (selected) {
				PaintRing(p, circle);
			}
		},
		crl::guard(box, [=](int index) {
			if (!index) {
				state->look.colored = false;
			} else if (index <= presets) {
				state->look.colored = true;
				state->look.first = QColor(QRgb(kPresets[index - 1].first));
				state->look.second = QColor(
					QRgb(kPresets[index - 1].second));
			} else {
				const auto was = state->look;
				ChooseColor(
					show,
					u"Первый цвет"_q,
					was.colored ? was.first : QColor(138, 43, 226),
					crl::guard(box, [=](QColor first) {
						ChooseColor(
							show,
							u"Второй цвет"_q,
							was.colored ? was.second : QColor(255, 110, 199),
							crl::guard(box, [=](QColor second) {
								state->look.colored = true;
								state->look.first = first;
								state->look.second = second;
								changed();
							}));
					}));
				return;
			}
			changed();
		})));
	state->changes.events() | rpl::on_next([=] {
		framesGrid->update();
		colorsGrid->update();
	}, box->lifetime());

	Ui::AddSkip(content);
	const auto banner = content->add(object_ptr<Ui::SettingsButton>(
		content,
		rpl::single(u"Баннер в шапке профиля"_q),
		st::settingsButtonNoIcon));
	const auto weak = base::make_weak(controller);
	banner->setClickedCallback([=] {
		if (const auto strong = weak.get()) {
			ShowBannerBox(strong, user);
		}
	});
	const auto about = Ui::AddDividerText(content, rpl::single(QString()));

	const auto refresh = [=] {
		if (state->active) {
			const auto till = QLocale(QLocale::Russian).toString(
				QDateTime::fromSecsSinceEpoch(state->expires).date(),
				u"d MMMM yyyy"_q);
			status->setText(u"Подписка действует до "_q + till);
			buy->setText(rpl::single(u"Продлить на 30 дней за %1 ₽"_q.arg(
				state->price)));
		} else {
			status->setText(state->onSale
				? u"Украшения можно примерить. Чтобы их увидели все, нужна подписка."_q
				: u"Украшения уже можно примерить. Подписка скоро появится в продаже."_q);
			buy->setText(rpl::single(u"Подключить за %1 ₽ в месяц"_q.arg(
				state->price)));
		}
		buyWrap->toggle(
			state->onSale && !state->buy.isEmpty(),
			anim::type::instant);
		about->setText(
			u"В подписке: рамка и цвет имени, которые видят все, значок рядом с именем, обычный Premium и %1 звёзд каждый день."_q.arg(state->stars));
	};

	const auto load = [=] {
		SignedGet(session, u"api/plus/me"_q, crl::guard(box, [=](
				QByteArray body,
				int code) {
			if (code != 200) {
				status->setText(ServiceMessage(
					body,
					u"Нет связи. Откройте окно ещё раз."_q));
				return;
			}
			const auto object = QJsonDocument::fromJson(body).object();
			const auto colors = object.value(u"colors"_q).toArray();
			auto look = PlusLook{
				.frameId = object.value(u"frame"_q).toString(),
			};
			if (colors.size() == 2) {
				look.first = QColor(colors.at(0).toString());
				look.second = QColor(colors.at(1).toString());
				look.colored = look.first.isValid()
					&& look.second.isValid();
			}
			const auto untouched = SameLook(state->look, state->saved);
			state->saved = look;
			if (untouched) {
				state->look = look;
			}
			state->active = object.value(u"active"_q).toBool();
			state->expires = int64(
				object.value(u"expires"_q).toDouble());
			state->price = object.value(u"price"_q).toInt(199);
			state->stars = object.value(u"stars"_q).toInt(50);
			state->onSale = object.value(u"on_sale"_q).toBool();
			state->buy = object.value(u"buy"_q).toString();
			state->loaded = true;
			refresh();
			changed();
		}));
	};
	load();

	box->addButton(tr::lng_settings_save(), [=] {
		if (!state->loaded || state->sending) {
			return;
		} else if (SameLook(state->look, state->saved)) {
			box->closeBox();
			return;
		} else if (!state->active) {
			show->showToast(
				u"Чтобы украшения увидели все, нужна подписка."_q);
			return;
		}
		state->sending = true;
		auto colors = QJsonArray();
		if (state->look.colored) {
			colors.push_back(state->look.first.name());
			colors.push_back(state->look.second.name());
		}
		auto object = QJsonObject();
		object.insert(u"frame"_q, state->look.frameId);
		object.insert(u"colors"_q, colors);
		SignedPost(
			session,
			u"api/plus/set"_q,
			"application/json",
			QJsonDocument(object).toJson(QJsonDocument::Compact),
			crl::guard(box, [=](QByteArray body, int code) {
				state->sending = false;
				if (code != 200) {
					show->showToast(ServiceMessage(
						body,
						u"Нет связи. Попробуйте ещё раз."_q));
					return;
				}
				PlusRefresh();
				show->showToast(u"Сохранено."_q);
				box->closeBox();
			}));
	});
	box->addButton(tr::lng_close(), [=] { box->closeBox(); });
}

void QuestsBox(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> controller) {
	struct State {
		Fn<void()> load;
		bool claiming = false;
	};
	const auto session = &controller->session();
	const auto show = controller->uiShow();
	const auto state = box->lifetime().make_state<State>();

	box->setTitle(rpl::single(u"Задания"_q));
	box->setWidth(st::boxWideWidth);
	const auto status = box->addRow(object_ptr<Ui::FlatLabel>(
		box,
		u"Загрузка…"_q,
		st::boxLabel));
	const auto list = box->verticalLayout()->add(
		object_ptr<Ui::VerticalLayout>(box->verticalLayout()));

	const auto claim = [=](const QString &id, int reward) {
		if (std::exchange(state->claiming, true)) {
			return;
		}
		auto object = QJsonObject();
		object.insert(u"id"_q, id);
		SignedPost(
			session,
			u"api/beta/quests/claim"_q,
			"application/json",
			QJsonDocument(object).toJson(QJsonDocument::Compact),
			crl::guard(box, [=](QByteArray body, int code) {
				state->claiming = false;
				if (code == 200) {
					session->credits().load(true);
					show->showToast(u"Награда получена: +%1 звёзд."_q.arg(
						reward));
				} else {
					show->showToast(ServiceMessage(
						body,
						u"Не получилось. Попробуйте ещё раз."_q));
				}
				state->load();
			}));
	};
	const auto addQuest = [=](const QJsonObject &quest) {
		const auto id = quest.value(u"id"_q).toString();
		const auto goal = std::max(quest.value(u"goal"_q).toInt(), 1);
		const auto have = quest.value(u"have"_q).toInt();
		const auto reward = quest.value(u"reward"_q).toInt();
		const auto ready = quest.value(u"state"_q).toString();
		const auto small = QMargins(0, st::boxLittleSkip, 0, 0);
		list->add(
			object_ptr<Ui::FlatLabel>(
				list,
				rpl::single(tr::bold(
					quest.value(u"title"_q).toString()
				).append(u"  "_q).append(Stars(reward))),
				st::boxLabel),
			st::boxRowPadding + small);
		list->add(
			object_ptr<Ui::FlatLabel>(
				list,
				quest.value(u"hint"_q).toString(),
				st::boxDividerLabel),
			st::boxRowPadding + small);
		if (ready == u"ready"_q) {
			const auto button = list->add(
				object_ptr<Ui::RoundButton>(
					list,
					rpl::single(u"Забрать награду"_q),
					st::defaultActiveButton),
				st::boxRowPadding + small,
				style::al_left);
			button->setTextTransform(
				Ui::RoundButtonTextTransform::NoTransform);
			button->setClickedCallback([=] { claim(id, reward); });
		} else if (ready == u"claimed"_q) {
			list->add(
				object_ptr<Ui::FlatLabel>(
					list,
					u"Награда получена"_q,
					st::boxDividerLabel),
				st::boxRowPadding + small);
		} else {
			const auto line = list->add(
				object_ptr<Ui::RpWidget>(list),
				st::boxRowPadding + small);
			line->resize(line->width(), st::normalFont->height);
			line->paintRequest() | rpl::on_next([=] {
				auto p = Painter(line);
				const auto text = u"%1 из %2"_q.arg(have).arg(goal);
				const auto textWidth = st::normalFont->width(text);
				const auto full = line->width()
					- textWidth
					- 2 * st::boxLittleSkip;
				const auto thickness = style::ConvertScale(5);
				const auto top = (line->height() - thickness) / 2;
				p.setFont(st::normalFont);
				p.setPen(st::windowSubTextFg);
				p.drawText(
					line->width() - textWidth,
					st::normalFont->ascent,
					text);
				auto hq = PainterHighQualityEnabler(p);
				p.setPen(Qt::NoPen);
				const auto bar = [&](int width, const QBrush &brush) {
					p.setBrush(brush);
					p.drawRoundedRect(
						0,
						top,
						width,
						thickness,
						thickness / 2.,
						thickness / 2.);
				};
				bar(full, st::windowBgOver->b);
				const auto part = std::min(have / float64(goal), 1.);
				if (part > 0.) {
					bar(
						std::max(int(full * part), thickness),
						st::windowBgActive->b);
				}
			}, line->lifetime());
		}
		Ui::AddSkip(list);
	};

	state->load = [=] {
		SignedGet(session, u"api/beta/quests"_q, crl::guard(box, [=](
				QByteArray body,
				int code) {
			const auto object = QJsonDocument::fromJson(body).object();
			const auto items = object.value(u"items"_q).toArray();
			if (code != 200) {
				status->setText(ServiceMessage(
					body,
					u"Нет связи. Откройте окно ещё раз."_q));
				return;
			}
			status->setText(object.value(u"young"_q).toBool()
				? u"Награды открываются через 7 дней после регистрации."_q
				: u"Выполняйте задания и получайте звёзды."_q);
			list->clear();
			const auto add = [&](const QString &title, bool daily) {
				auto first = true;
				for (const auto &value : items) {
					const auto quest = value.toObject();
					const auto day = (quest.value(u"period"_q).toString()
						== u"day"_q);
					if (day != daily) {
						continue;
					}
					if (std::exchange(first, false)) {
						Ui::AddSkip(list);
						Ui::AddSubsectionTitle(list, rpl::single(title));
					}
					addQuest(quest);
				}
			};
			add(u"Ежедневные"_q, true);
			add(u"Недельные"_q, false);
			list->resizeToWidth(box->width());
		}));
	};
	state->load();
	box->addButton(tr::lng_close(), [=] { box->closeBox(); });
}

struct TransferRules {
	int64 fee = 5;
	int64 minimum = 10;
};

void SendTransfer(
		not_null<Main::Session*> session,
		not_null<UserData*> user,
		int64 amount,
		Fn<void(bool)> done) {
	const auto invoice = MTP_inputInvoiceStars(
		MTP_inputStorePaymentStarsGift(
			user->inputUser(),
			MTP_long(amount),
			MTP_string("XTR"),
			MTP_long(amount)));
	session->api().request(MTPpayments_GetPaymentForm(
		MTP_flags(0),
		invoice,
		MTPDataJSON()
	)).done([=](const MTPpayments_PaymentForm &result) {
		const auto formId = result.match([](const auto &data) {
			return data.vform_id().v;
		});
		session->api().request(MTPpayments_SendStarsForm(
			MTP_long(formId),
			invoice
		)).done([=](const MTPpayments_PaymentResult &result) {
			result.match([&](const MTPDpayments_paymentResult &data) {
				session->api().applyUpdates(data.vupdates());
				done(true);
			}, [&](const MTPDpayments_paymentVerificationNeeded &data) {
				done(false);
			});
			session->credits().load(true);
		}).fail([=] {
			done(false);
		}).send();
	}).fail([=] {
		done(false);
	}).send();
}

void TransferBox(
		not_null<Ui::GenericBox*> box,
		not_null<Window::SessionController*> controller,
		not_null<UserData*> user) {
	struct State {
		int64 balance = 0;
		bool sending = false;
	};
	const auto session = &controller->session();
	const auto show = controller->uiShow();
	const auto state = box->lifetime().make_state<State>();
	const auto &config = session->appConfig();
	const auto rules = TransferRules{
		.fee = config.get<int64>(u"stars_transfer_fee_percent"_q, 5),
		.minimum = config.get<int64>(u"stars_transfer_min"_q, 10),
	};

	box->setTitle(rpl::single(u"Перевести звёзды"_q));
	box->addRow(object_ptr<Ui::FlatLabel>(
		box,
		u"Получатель: "_q + user->name(),
		st::boxLabel));
	const auto wrap = box->addRow(object_ptr<Ui::RpWidget>(box));
	const auto field = Ui::CreateChild<Ui::NumberInput>(
		wrap,
		st::defaultInputField,
		rpl::single(u"Сколько звёзд"_q),
		QString(),
		9'999'999);
	wrap->resize(wrap->width(), field->height());
	wrap->widthValue() | rpl::on_next([=](int width) {
		field->move(0, 0);
		field->resize(width, field->height());
	}, wrap->lifetime());
	box->setFocusCallback([=] { field->setFocusFast(); });
	const auto skip = QMargins(0, st::boxLittleSkip, 0, 0);
	const auto hint = box->addRow(
		object_ptr<Ui::FlatLabel>(box, st::boxLabel),
		st::boxRowPadding + skip);
	const auto balance = box->addRow(
		object_ptr<Ui::FlatLabel>(box, st::boxLabel),
		st::boxRowPadding + skip);
	box->addRow(
		object_ptr<Ui::FlatLabel>(
			box,
			u"Стартовые звёзды переводить нельзя. Перевод доступен через 3 дня после регистрации."_q,
			st::boxDividerLabel),
		st::boxRowPadding + skip);

	const auto amount = [=] {
		return int64(field->getLastText().toLongLong());
	};
	const auto refresh = [=] {
		const auto value = amount();
		const auto fee = (value * rules.fee + 99) / 100;
		const auto text = [](const QString &value) {
			return TextWithEntities{ value };
		};
		hint->setMarkedText((value > state->balance)
			? text(u"Не хватает "_q).append(Stars(value - state->balance))
			: (value >= rules.minimum)
			? text(u"Получит "_q).append(Stars(value - fee)).append(
				u", комиссия "_q).append(Stars(fee))
			: text(u"Минимум "_q).append(Stars(rules.minimum)).append(
				u", комиссия %1%"_q.arg(rules.fee)));
		balance->setMarkedText(
			text(u"Баланс: "_q).append(Stars(state->balance)));
	};
	QObject::connect(field, &Ui::MaskedInputField::changed, box, refresh);
	session->credits().load(true);
	session->credits().balanceValue(
	) | rpl::on_next([=](CreditsAmount value) {
		state->balance = value.whole();
		refresh();
	}, box->lifetime());

	const auto send = [=] {
		const auto value = amount();
		if (state->sending) {
			return;
		} else if (value < rules.minimum || value > state->balance) {
			field->showError();
			return;
		}
		const auto confirmed = crl::guard(box, [=](Fn<void()> close) {
			close();
			if (std::exchange(state->sending, true)) {
				return;
			}
			SendTransfer(session, user, value, crl::guard(box, [=](bool ok) {
				state->sending = false;
				if (ok) {
					show->showToast(u"Переведено звёзд: %1."_q.arg(
						Lang::FormatCountDecimal(value)));
					box->closeBox();
				} else {
					show->showToast(
						u"Не получилось. Проверьте баланс: стартовые звёзды переводить нельзя, а аккаунт должен быть старше 3 дней."_q);
				}
			}));
		});
		show->show(Ui::MakeConfirmBox({
			.text = u"Перевести %1 звёзд? Получатель: %2. Отменить перевод будет нельзя."_q
				.arg(Lang::FormatCountDecimal(value))
				.arg(user->name()),
			.confirmed = confirmed,
			.confirmText = u"Перевести"_q,
		}));
	};
	QObject::connect(field, &Ui::MaskedInputField::submitted, box, send);
	box->addButton(rpl::single(u"Перевести"_q), send);
	box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
}

} // namespace

bool FeaturesEnabled(not_null<Main::Session*> session) {
	return session->appConfig().get<bool>(
		u"stars_transfer_enabled"_q,
		false);
}

void ShowPlusBox(not_null<Window::SessionController*> controller) {
	controller->show(Box(PlusBox, controller));
}

void ShowPlusInfoBox(
		not_null<Window::SessionController*> controller,
		const QString &name) {
	const auto weak = base::make_weak(controller);
	controller->show(Ui::MakeConfirmBox({
		.text = name + u" — подписчик Mechagram Premium."_q,
		.confirmed = [=](Fn<void()> close) {
			close();
			if (const auto strong = weak.get()) {
				ShowPlusBox(strong);
			}
		},
		.confirmText = u"Подробнее"_q,
		.cancelText = tr::lng_close(tr::now),
		.title = u"Mechagram Premium"_q,
	}));
}

void ShowQuestsBox(not_null<Window::SessionController*> controller) {
	controller->show(Box(QuestsBox, controller));
}

void ShowMarket(not_null<Window::SessionController*> controller) {
	const auto user = controller->session().user();
	const auto loading = std::make_shared<rpl::lifetime>();
	*loading = Ui::ShowStarGiftResale(
		controller,
		user,
		0,
		u"Mechagram Market"_q,
		[=] { crl::on_main([=] { loading->destroy(); }); });
}

bool CanTransferStars(not_null<PeerData*> peer) {
	const auto user = peer->asUser();
	return user
		&& !user->isSelf()
		&& !user->isBot()
		&& !user->isInaccessible()
		&& !user->isServiceUser()
		&& FeaturesEnabled(&peer->session());
}

void ShowTransferBox(
		not_null<Window::SessionController*> controller,
		not_null<UserData*> user) {
	controller->show(Box(TransferBox, controller, user));
}

} // namespace Mechagram
