// The explorer's model against a device: open it, add a control for one of its parameters, and the control follows the device and drives it.
#include "Explorer.h"

#include <pxs/OscService.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <algorithm>
#include <cmath>
#include <cstdio>

static int failures = 0;
#define CHECK(condition) do { if (!(condition)) { std::fprintf(stderr, "FAILED %s:%d %s\n", __FILE__, __LINE__, #condition); ++failures; } } while (0)

static void pump(const std::function<bool()> &until, int ms = 3000)
{
    QElapsedTimer t;
    t.start();
    while (!until() && t.elapsed() < ms) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
}

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    pxs::core::tree::Tree tree;
    double level = 0.25;
    bool on = false;
    auto p = std::make_unique<pxs::core::tree::Parameter>("level", "Level", pxs::core::tree::Parameter::Type::Float);
    p->range(0, 1).bind([&] { return pxs::core::Value(level); }, [&](const pxs::core::Value &v) { level = v.number().value_or(0.0); });
    tree.add("/mix/level", std::move(p));
    auto q = std::make_unique<pxs::core::tree::Parameter>("on", "On", pxs::core::tree::Parameter::Type::Bool);
    q->bind([&] { return pxs::core::Value(on); }, [&](const pxs::core::Value &v) { on = v.truthy(); });
    tree.add("/mix/on", std::move(q));
    double vu = 0.4;
    auto vuParam = std::make_unique<pxs::core::tree::Parameter>("vu", "Vu", pxs::core::tree::Parameter::Type::Float);
    vuParam->range(0, 1).bind([&] { return pxs::core::Value(vu); }, [&](const pxs::core::Value &) {}).readOnly();
    tree.add("/mix/vu", std::move(vuParam));
    tree.addSignal("/in/knob", "f", "A knob of a controller");
    tree.addSignal("/in/hit", "N");
    QString title = "Intro";
    auto titleParam = std::make_unique<pxs::core::tree::Parameter>("title", "Title", pxs::core::tree::Parameter::Type::Text);
    titleParam->bind([&] { return pxs::core::Value(title.toStdString()); }, [&](const pxs::core::Value &v) { title = QString::fromStdString(v.text()); });
    tree.add("/mix/title", std::move(titleParam));
    std::vector<double> synced; // a message of several values (f, f, i): what came last
    tree.addAction("/clock/sync", "ffi", [&](const pxs::core::ValueList &v) { synced.clear(); for (const auto &x : v) synced.push_back(x.number().value_or(-1)); return true; });
    int gone = 0;
    tree.addAction("/clock/go", "N", [&](const pxs::core::ValueList &) { ++gone; return true; });
    pxs::OscService service(&tree, "Device");
    CHECK(service.start(0, 0, false));

    Explorer ex;
    const quint64 dev = ex.addDevice("Device", "127.0.0.1", service.httpPort());
    CHECK(ex.addDevice("Device", "127.0.0.1", service.httpPort()) == dev); // the same one
    CHECK(ex.addControl(dev, "/mix/level") == 0); // not open yet
    bool ready = false;
    QObject::connect(&ex, &Explorer::deviceReady, [&](quint64) { ready = true; });
    ex.openDevice(dev);
    pump([&] { return ready; });
    CHECK(ready);

    const quint64 rev = ex.revision();
    const quint64 id = ex.addControl(dev, "/mix/level");
    CHECK(id != 0 && ex.revision() > rev);
    CHECK(ex.addControl(dev, "/nowhere") == 0);
    const quint64 toggle = ex.addControl(dev, "/mix/on");
    CHECK(toggle != 0);
    CHECK(ex.controls().size() == 2);
    auto c = ex.control(id);
    CHECK(c && c->name == "mix/level" && c->key == "mix_level" && c->value == 0.25 && c->max == 1);

    level = 0.9; // the device moves: the control follows
    pump([&] { return ex.control(id)->value == 0.9; });
    CHECK(ex.control(id)->value == 0.9);

    CHECK(ex.setValue(id, 0.4)); // the control drives the device
    pump([&] { return std::abs(level - 0.4) < 1e-6; });
    CHECK(std::abs(level - 0.4) < 1e-6); // over OSC: a float
    CHECK(ex.setValue(toggle, 1));
    pump([&] { return on; });
    CHECK(on);

    pxs::controls::Control renamed = *ex.control(id);
    renamed.name = "Master";
    CHECK(ex.update(id, renamed) && ex.control(id)->key == "master" && ex.control(id)->boundParam == "/mix/level");
    CHECK(ex.remove(id) && !ex.control(id) && ex.controls().size() == 1);
    CHECK(!ex.remove(id));

    // Two parameters make a pad, 0..1 on each, mapped to each one's range
    auto r = std::make_unique<pxs::core::tree::Parameter>("rate", "Rate", pxs::core::tree::Parameter::Type::Float);
    double rate = 10;
    r->range(0, 20).bind([&] { return pxs::core::Value(rate); }, [&](const pxs::core::Value &v) { rate = v.number().value_or(0.0); });
    tree.add("/mix/rate", std::move(r));
    ready = false;
    ex.openDevice(dev);
    ex.device(dev)->client->refresh();
    pump([&] { return ex.device(dev)->client->tree().find("/mix/rate") != nullptr; });
    level = 0.5;
    const quint64 pad = ex.addPad(dev, "/mix/level", "/mix/rate");
    CHECK(pad != 0);
    pump([&] { return ex.control(pad)->points.size() == 1 && std::abs(ex.control(pad)->points[0][0] - 0.5) < 1e-6; }); // asked for when it was added
    auto pc = ex.control(pad);
    CHECK(pc && pc->kind == pxs::controls::Control::Kind::Points && pc->balls.size() == 1 && pc->balls[0].px == "/mix/level" && pc->balls[0].maxY == 20);
    pump([&] { return std::abs(ex.control(pad)->points[0][1] - 10) < 1e-6; });
    CHECK(std::abs(ex.control(pad)->points[0][1] - 10) < 1e-6 && pc->boundLabel == "Device:/mix/level, /mix/rate");
    CHECK(ex.setPoints(pad, {0.25, 15}));
    pump([&] { return std::abs(rate - 15) < 1e-4; });
    CHECK(std::abs(level - 0.25) < 1e-4 && std::abs(rate - 15) < 1e-4);
    { // a ball added from the page, on addresses of its own, with a range of its own
        auto changed = *ex.control(pad);
        changed.applyProps(QJsonObject{{"balls", QJsonArray{changed.balls[0].toJson(), QJsonObject{{"x", "/mix/rate"}, {"y", "/mix/level"}, {"minX", 0}, {"maxX", 40}}}}});
        CHECK(ex.update(pad, changed));
        auto two = ex.control(pad);
        CHECK(two && two->count == 2 && two->balls[1].px == "/mix/rate" && two->balls[1].maxX == 40 && two->points.size() == 2);
        CHECK(ex.setPoints(pad, {0.25, 15, 20, 0.5}));
        pump([&] { return std::abs(rate - 20) < 1e-4; });
        CHECK(std::abs(rate - 20) < 1e-4 && std::abs(level - 0.5) < 1e-4);
        ex.setPoints(pad, {0.25, 15, 10, 0.25});
        pump([&] { return std::abs(rate - 10) < 1e-4; });
    }
    CHECK(ex.addControl(dev, "/mix/level", "knob") != 0);
    CHECK(ex.controls().back().widget == "knob" && ex.controls().back().boundLabel == "Device:/mix/level");
    { // The preferences: the widget a dropped parameter becomes, and sizes kept within the grid
        ex.setPrefs(QJsonObject{{"widgets", QJsonObject{{"float", "knob"}, {"bool", "nonsense"}}}, {"sizes", QJsonObject{{"knob", QJsonArray{99, 0}}, {"nope", QJsonArray{1, 1}}}}});
        const QJsonObject p = ex.prefs();
        CHECK(p.value("widgets").toObject().value("float").toString() == "knob" && !p.value("widgets").toObject().contains("bool"));
        CHECK(p.value("sizes").toObject().value("knob").toArray()[0].toInt() == 12 && p.value("sizes").toObject().value("knob").toArray()[1].toInt() == 1 && !p.value("sizes").toObject().contains("nope"));
        const quint64 viaPrefs = ex.addControl(dev, "/mix/level");
        CHECK(viaPrefs && ex.control(viaPrefs)->widget == "knob");
        ex.setPrefs({});
        // With nothing chosen: a number is a horizontal slim fader, and every widget is its smallest
        const QJsonObject d = ex.prefs();
        CHECK(d.value("widgets").toObject().value("float").toString() == "slim" && d.value("widgets").toObject().value("int").toString() == "slim");
        CHECK(d.value("inspector").toString() == "always" && d.value("physics").toString() == "knob");
        CHECK(d.value("pages").toString() == "shared");
        ex.setPrefs({{"pages", "perScreen"}});
        CHECK(ex.prefs().value("pages").toString() == "perScreen");
        ex.setPrefs({{"pages", "nope"}});
        CHECK(ex.prefs().value("pages").toString() == "shared");
        ex.setPrefs({{"inspector", "onDemand"}, {"physics", "vfader"}, {"widgets", QJsonObject()}});
        CHECK(ex.prefs().value("inspector").toString() == "onDemand" && ex.prefs().value("physics").toString() == "vfader");
        ex.setPrefs({{"inspector", "x"}, {"physics", "bogus"}});
        CHECK(ex.prefs().value("inspector").toString() == "always" && ex.prefs().value("physics").toString() == "knob");
        ex.setPrefs({});
        CHECK(d.value("sizes").toObject().value("slim").toArray() == QJsonArray({2, 1}) && d.value("sizes").toObject().value("vfader").toArray() == QJsonArray({1, 3}));
        CHECK(d.value("sizes").toObject().value("knob").toArray() == QJsonArray({2, 2}) && d.value("sizes").toObject().value("led").toArray() == QJsonArray({1, 1}));
        CHECK(d.value("sizes").toObject().value("pad").toArray() == QJsonArray({3, 3}) && d.value("sizes").toObject().value("adsr").toArray() == QJsonArray({4, 2}) &&
              d.value("sizes").toObject().value("multi").toArray() == QJsonArray({4, 3}) && d.value("sizes").toObject().value("hmulti").toArray() == QJsonArray({4, 3}));
        const quint64 byDefault = ex.addControl(dev, "/mix/level");
        CHECK(byDefault && ex.control(byDefault)->widget == "slim");
    }
    const quint64 plain = ex.addControl(dev, "/mix/level", "hold");
    CHECK(plain != 0 && ex.control(plain)->widget.isEmpty()); // a widget of another kind is ignored

    using pxs::controls::Control;
    // A node: all it holds, in a group of the page or in a page of its own; and the list goes back as it was
    {
        const std::vector<Control> before = ex.controls();
        CHECK(ex.countNode(dev, "/mix") == 5); // level, on, vu (a view), title (words)
        CHECK(ex.countNode(dev, "/nowhere") == 0);
        CHECK(ex.addNode(dev, "/mix", false, 0).startsWith("Added a group"));
        size_t groups = 0, held = 0;
        quint64 groupId = 0;
        for (const Control &c : ex.controls()) if (c.kind == Control::Kind::Group) { ++groups; groupId = c.id; }
        for (const Control &c : ex.controls()) if (c.group == groupId && groupId) ++held;
        CHECK(groups == 1 && held == 5);
        CHECK(ex.addNode(dev, "/mix", true, 0).startsWith("Added a page"));
        quint64 pageId = 0;
        for (const Control &c : ex.controls()) if (c.kind == Control::Kind::Group && c.name.toLower() == "mix" && c.id != groupId) pageId = c.id;
        CHECK(pageId && ex.control(pageId)->group == 0);
        CHECK(ex.restore(before) && ex.controls().size() == before.size());
    }

    // What cannot be set is shown: a meter; a number that can be set can be shown too
    {
        // A signal (a stream with no value of its own) is shown, marked, and nothing sets it
        CHECK(ex.widgetsFor(dev, "/in/knob").first().first == "meter");
        const quint64 sig = ex.addControl(dev, "/in/knob");
        CHECK(sig && ex.control(sig)->signal && ex.control(sig)->widget == "meter" && !ex.control(sig)->toJson().value("signal").isUndefined());
        // A signal with no value ("N") is a lamp: what it shows is how many came, and it changes with each one
        const auto hitWidgets = ex.widgetsFor(dev, "/in/hit");
        CHECK(hitWidgets.size() == 1 && hitWidgets.first().first == "led");
        const quint64 hit = ex.addControl(dev, "/in/hit");
        CHECK(hit && ex.control(hit)->kind == Control::Kind::Button && ex.control(hit)->widget == "led" && ex.control(hit)->readOnly && ex.control(hit)->signal);
        pump([] { return false; }, 300); // the device is asked to tell it (LISTEN): what is fired before that is not heard
        const double hitsBefore = ex.control(hit)->value;
        tree.fire("/in/hit", {});
        pump([&] { return ex.control(hit)->value != hitsBefore; });
        CHECK(ex.control(hit)->value != hitsBefore);
        for (int i = 0; i < 2; ++i) { // each one, not only the first: the same message again changes the count again
            const double was = ex.control(hit)->value;
            tree.fire("/in/hit", {});
            pump([&] { return ex.control(hit)->value > was; });
            CHECK(ex.control(hit)->value > was);
        }
        CHECK(!ex.setValue(hit, 1)); // nothing sets it
        CHECK(!ex.control(ex.addControl(dev, "/mix/level"))->signal);
        CHECK(ex.widgetsFor(dev, "/mix/vu").first().first == "meter");
        const auto vuWidgets = ex.widgetsFor(dev, "/mix/vu");
        CHECK(std::any_of(vuWidgets.begin(), vuWidgets.end(), [](const auto &w) { return w.first == "vfader"; })); // a fader that only shows
        const quint64 view = ex.addControl(dev, "/mix/vu");
        CHECK(view && ex.control(view)->widget == "meter" && std::abs(ex.control(view)->value - 0.4) < 1e-6);
        CHECK(!ex.setValue(view, 0.9) || std::abs(vu - 0.4) < 1e-9); // nothing sets it
        const quint64 graph = ex.addControl(dev, "/mix/level", "graph");
        CHECK(graph && ex.control(graph)->widget == "graph");
    }

    // Words ("s" with no values to choose from): a text field that follows the device and sets it
    {
        const auto w = ex.widgetsFor(dev, "/mix/title");
        CHECK(w.size() == 2 && w.first().first == "field" && w.last().first == "readout");
        const quint64 text = ex.addControl(dev, "/mix/title");
        CHECK(text && ex.control(text)->kind == Control::Kind::Text && ex.control(text)->text == "Intro");
        CHECK(ex.control(text)->wireJson().value("value").toString() == "Intro" && ex.control(text)->wireJson().value("kind").toString() == "text");
        CHECK(ex.setText(text, "Act 2"));
        pump([&] { return title == "Act 2"; });
        CHECK(title == "Act 2");
        title = "Finale"; // the device changes it: the field follows
        pump([&] { return ex.control(text)->text == "Finale"; });
        CHECK(ex.control(text)->text == "Finale");
        const Control back = Control::fromJson(ex.control(text)->toJson());
        CHECK(back.kind == Control::Kind::Text && back.text == "Finale");
        CHECK(ex.addControl(dev, "/mix/title", "readout") && !ex.setText(id, "no")); // a slider takes no words
    }

    // A tile is named by the last two words of its address
    CHECK(ex.control(ex.addControl(dev, "/mix/title"))->name == "mix/title");

    // An action with no value: a button that sends it, with nothing
    {
        const quint64 go = ex.addControl(dev, "/clock/go");
        CHECK(go && ex.control(go)->kind == Control::Kind::Button && ex.control(go)->widget == "push" && ex.control(go)->name == "clock/go");
        CHECK(ex.setValue(go, 1));
        ex.setValue(go, 0);
        pump([&] { return gone == 1; });
        CHECK(gone == 1);
    }

    // A message of several values: all of them as words, or each one on its own ("#2")
    {
        const auto whole = ex.widgetsFor(dev, "/clock/sync");
        CHECK(!whole.isEmpty() && whole.first().first == "field");
        const QJsonObject tree = ex.treeJson(dev);
        CHECK(QJsonDocument(tree).toJson().contains("/clock/sync#3"));
        CHECK(ex.widgetsFor(dev, "/clock/sync#4").isEmpty());
        const quint64 all = ex.addControl(dev, "/clock/sync");
        CHECK(all && ex.control(all)->kind == Control::Kind::Text && ex.control(all)->name == "clock/sync");
        CHECK(ex.setText(all, "0.5 0.25 3"));
        pump([&] { return synced.size() == 3; });
        CHECK(synced == std::vector<double>({0.5, 0.25, 3}));
        CHECK(!ex.setText(all, "0.5")); // not enough words
        const quint64 second = ex.addControl(dev, "/clock/sync#2");
        CHECK(second && ex.control(second)->kind == Control::Kind::Slider && ex.control(second)->name == "clock/sync #2");
        synced.clear();
        CHECK(ex.setValue(second, 0.75));
        pump([&] { return synced.size() == 3; });
        CHECK(synced.size() == 3 && std::abs(synced[1] - 0.75) < 1e-6);
        const quint64 third = ex.addControl(dev, "/clock/sync#3");
        CHECK(third && ex.control(third)->kind == Control::Kind::Slider);
        CHECK(ex.countNode(dev, "/clock/sync") == 3); // each of its values, as a group
    }

    // Pages: one added, emptied, removed; all cleared
    {
        const size_t start = ex.controls().size();
        const quint64 page = ex.addPage("Mine");
        CHECK(page && ex.control(page)->name == "Mine" && ex.control(page)->group == 0);
        CHECK(ex.addControl(dev, "/mix/level", QString(), page) != 0 && ex.addControl(dev, "/mix/on", QString(), page) != 0);
        CHECK(ex.clearPage(page) == 2 && ex.controls().size() == start + 1);
        CHECK(ex.addControl(dev, "/mix/level", QString(), page) != 0);
        CHECK(ex.removePage(page) == 1 && ex.controls().size() == start);
        CHECK(ex.removePage(page) == -1);
        const std::vector<Control> before = ex.controls();
        CHECK(ex.clearAll(true) == int(before.size()) && ex.controls().size() == 1);
        CHECK(ex.restore(before) && ex.controls().size() == before.size());
    }

    // The interface is kept and found again
    const QJsonObject saved = ex.toJson();
    CHECK(saved.value("devices").toArray().size() == 1);
    const size_t count = ex.controls().size();
    Explorer other;
    CHECK(!other.fromJson(QJsonObject{{"format", "nope"}}));
    CHECK(other.fromJson(saved));
    CHECK(other.controls().size() == count);
    CHECK(other.devices().size() == 1 && other.devices()[0]->name == "Device");
    bool back = false;
    QObject::connect(&other, &Explorer::deviceReady, [&](quint64) { back = true; });
    pump([&] { return back; });
    CHECK(back);
    quint64 padId = 0;
    for (const auto &c : other.controls()) if (c.kind == pxs::controls::Control::Kind::Points && !c.balls.empty() && c.balls[0].py == "/mix/rate") padId = c.id;
    CHECK(padId && other.control(padId)->boundScope == other.devices()[0]->id);
    pump([&] { return other.control(padId)->points.size() == 2 && std::abs(other.control(padId)->points[0][0] - 0.25) < 1e-3; });
    CHECK(other.control(padId)->points.size() == 2 && std::abs(other.control(padId)->points[0][0] - 0.25) < 1e-3);

    // A macro: one control, several parameters, each in its own range; kept and found again with its devices
    {
        const quint64 macro = ex.addMacro({{dev, "/mix/level"}, {dev, "/mix/rate"}, {dev, "/mix/on"}}, "slider");
        CHECK(macro != 0);
        const auto m = ex.control(macro);
        CHECK(m && m->macro() && !m->bound() && m->targets.size() == 3 && m->targets[1].outMax == 20 && m->targets[0].outMax == 1);
        for (const auto &c : ex.controls()) if (c.id == macro) CHECK(c.targets[1].label == "Device:/mix/rate"); // what the page shows
        // The range of one is narrowed from the page, another is inverted
        pxs::controls::Control edited = *m;
        edited.applyProps(QJsonObject{{"targets", QJsonArray{QJsonObject{{"i", 0}, {"min", 0.2}, {"max", 0.6}}, QJsonObject{{"i", 1}, {"min", 20}, {"max", 0}}, QJsonObject{{"i", 2}}}}});
        CHECK(ex.update(macro, edited));
        CHECK(ex.setValue(macro, 0.5));
        pump([&] { return std::abs(level - 0.4) < 1e-6 && std::abs(rate - 10) < 1e-6; });
        CHECK(std::abs(level - 0.4) < 1e-6 && std::abs(rate - 10) < 1e-6); // 0.2..0.6 and 20..0 at the middle
        CHECK(ex.setValue(macro, 1));
        pump([&] { return std::abs(rate) < 1e-6 && on; });
        CHECK(std::abs(level - 0.6) < 1e-6 && std::abs(rate) < 1e-6 && on); // the switch from 0.5
        const quint64 scene = ex.addMacro({{dev, "/mix/level"}}, "button");
        CHECK(scene && ex.control(scene)->kind == pxs::controls::Control::Kind::Button && ex.control(scene)->widget == "tap");
        level = 0;
        CHECK(ex.addToMacro(scene, {{dev, "/mix/rate"}}) == 1 && ex.control(scene)->targets.size() == 2);
        Explorer back;
        CHECK(back.fromJson(ex.toJson()));
        quint64 found = 0;
        for (const auto &c : back.controls()) if (c.macro() && c.targets.size() == 3) found = c.id;
        CHECK(found && back.control(found)->targets[0].scope == back.devices()[0]->id && back.control(found)->targets[0].outMin == 0.2);
        ex.remove(macro);
        ex.remove(scene);
    }

    // The page is served on the loopback
    CHECK(ex.serve() && ex.pageUrl().startsWith("http://127.0.0.1:"));

    if (!failures) std::printf("explorer: ok\n");
    return failures ? 1 : 0;
}
