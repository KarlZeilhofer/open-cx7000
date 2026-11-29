#include <cx7000/native_retain_config.hpp>
#include "../src/native_objects.hpp"

#include <functional>
#include <iostream>
#include <stdexcept>

namespace {
using namespace cx7000;
using namespace cx7000::native;
void check(bool value, const char* message) { if (!value) throw std::runtime_error(message); }
void rejects(const std::function<void()>& operation, const char* message)
{
    bool rejected = false;
    try { operation(); } catch (const std::exception&) { rejected = true; }
    check(rejected, message);
}
std::string command(unsigned group, std::string_view data, std::string_view key = "Init15\\IO: OP")
{
    return "<InitCmd><key>" + std::string(key) + "</key><port>10</port><iGrp>" + std::to_string(group)
        + "</iGrp><iOffs>0</iOffs><data>" + std::string(data) + "</data></InitCmd>";
}
std::string config(std::string_view commands)
{
    return "<TcBootProject Platform=\"TwinCAT OS (ARMV7-M)\"><Unrelated value=\"preserved\"/>"
        "<InitCmds>" + std::string(commands) + "</InitCmds></TcBootProject>";
}
std::string object(unsigned type, unsigned id, std::string_view name = "Foreign object")
{
    Bytes bytes(180, 0);
    patch(bytes, 0, type); patch(bytes, 8, 0xf0); patch(bytes, 12, 0x64000000); patch(bytes, 16, id);
    std::copy(name.begin(), name.end(), bytes.begin() + 48);
    return command(3, hex(bytes), "Init10\\IO: Create TComObj PREOP");
}
std::string edit(const std::string& input, const std::function<void(tinyxml2::XMLDocument&)>& fn)
{
    tinyxml2::XMLDocument doc;
    check(doc.Parse(input.c_str()) == tinyxml2::XML_SUCCESS, "Invalid test XML");
    fn(doc);
    tinyxml2::XMLPrinter printer; doc.Print(&printer); return printer.CStr();
}
tinyxml2::XMLElement* commands(tinyxml2::XMLDocument& doc)
{
    return doc.FirstChildElement("TcBootProject")->FirstChildElement("InitCmds");
}
tinyxml2::XMLElement* nov(tinyxml2::XMLDocument& doc)
{
    for (auto* node = commands(doc)->FirstChildElement(); node; node = node->NextSiblingElement()) {
        if (text(node, "iGrp") == "3" && word(unhex(text(node, "data")), 0) == 0x03010062) return node;
    }
    throw std::runtime_error("No generated NOVRAM");
}
tinyxml2::XMLElement* activation(tinyxml2::XMLDocument& doc)
{
    for (auto* node = commands(doc)->FirstChildElement(); node; node = node->NextSiblingElement())
        if (text(node, "iGrp") == "259") return node;
    throw std::runtime_error("No activation batch");
}
void cases()
{
    // Synthetic object records: no vendor boot files or controller access.
    const auto base = config(object(0x99990000, 0x03010010) + command(259, "10000103AA00BBCC"));
    const auto generated = compile_native_retain_config(base);
    check(generated.object_id == 0x03010020, "Object allocation did not avoid occupied device block");
    check(compile_native_retain_config(generated.xml).xml == generated.xml, "Owned pair is not idempotent");
    check(normalize_native_retain_config(generated.xml) == normalize_native_retain_config(base),
          "Normalization changed original unrelated bytes or uppercase hex");
    verify_native_retain_config_replacement(base, generated.xml);
    edit(generated.xml, [&](auto& doc) {
        const auto data = unhex(text(activation(doc), "data"));
        check(data.size() == 16 && word(data, 8) == generated.object_id + 1 && word(data, 12) == generated.object_id,
              "SPI/NOV activation order or prefix changed");
        check(text(activation(doc), "data").starts_with("10000103AA00BBCC"), "Hex prefix was rewritten");
        unsigned count = 0;
        for (auto* node = commands(doc)->FirstChildElement(); node; node = node->NextSiblingElement()) {
            if (text(node, "iGrp") != "3") continue;
            const auto parsed = cx7000::native::object(unhex(text(node, "data")));
            if (parsed.type == 0x03010062) {
                check(parsed.id == generated.object_id && word(parsed.field(0x03010062), 4) == 8192,
                      "Wrong physical NOVRAM window");
                check(word(parsed.field(0x03008007), 0, 2) == 11, "Wrong CCAT slot");
            }
            ++count;
        }
        check(count == 3, "Unexpected object count");
    });
    const auto empty = config("");
    const auto dedicated = compile_native_retain_config(empty);
    check(dedicated.object_id == 0x03010010, "Empty config object allocation changed");
    check(normalize_native_retain_config(dedicated.xml) == normalize_native_retain_config(empty), "Dedicated batch was not removed");
    verify_native_retain_config_replacement(dedicated.xml, empty);

    auto bad = edit(generated.xml, [](auto& doc) {
        auto* node = nov(doc); auto data = unhex(text(node, "data")); data.back() = 1;
        node->FirstChildElement("data")->SetText(hex(data).c_str());
    });
    rejects([&] { normalize_native_retain_config(bad); }, "Nonzero native object tail was normalized");
    bad = edit(generated.xml, [](auto& doc) {
        auto* node = nov(doc); auto data = unhex(text(node, "data")); patch(data, 24, 8);
        node->FirstChildElement("data")->SetText(hex(data).c_str());
    });
    rejects([&] { compile_native_retain_config(bad); }, "Modified owned object was reused");
    bad = edit(generated.xml, [](auto& doc) { commands(doc)->DeleteChild(nov(doc)); });
    rejects([&] { normalize_native_retain_config(bad); }, "Incomplete pair was stripped");
    bad = edit(generated.xml, [](auto& doc) {
        auto* node = nov(doc); commands(doc)->InsertFirstChild(node);
    });
    rejects([&] { normalize_native_retain_config(bad); }, "NOV-before-SPI order was accepted");
    bad = edit(generated.xml, [](auto& doc) { commands(doc)->DeleteChild(activation(doc)); });
    rejects([&] { normalize_native_retain_config(bad); }, "Missing activation was accepted");
    bad = edit(generated.xml, [&](auto& doc) {
        auto* node = activation(doc); auto data = unhex(text(node, "data")); append(data, generated.object_id);
        node->FirstChildElement("data")->SetText(hex(data).c_str());
    });
    rejects([&] { normalize_native_retain_config(bad); }, "Additional owned object references were stripped");
    bad = edit(generated.xml, [](auto& doc) { nov(doc)->SetAttribute("foreign", "metadata"); });
    rejects([&] { normalize_native_retain_config(bad); }, "Owned command mutation was hidden");
    bad = edit(generated.xml, [](auto& doc) {
        doc.FirstChildElement("TcBootProject")->FirstChildElement("Unrelated")->SetAttribute("value", "changed");
    });
    rejects([&] { verify_native_retain_config_replacement(base, bad); }, "Unrelated XML mutation was accepted");

    for (unsigned type : {0x03010065U, 0x03010068U}) {
        const auto foreign = config(object(type, 0x03010030));
        rejects([&] { compile_native_retain_config(foreign); }, "Foreign retain/SPI ownership was adopted");
        check(normalize_native_retain_config(foreign) == edit(foreign, [](auto&) {}), "Foreign object was normalized away");
    }
    // A foreign NOV uses one real declared type parameter; it is never adopted.
    auto foreign_nov = edit(dedicated.xml, [](auto& doc) {
        auto* node = nov(doc); auto data = unhex(text(node, "data"));
        std::fill(data.begin() + 48, data.begin() + 176, 0); data[48] = 'X';
        node->FirstChildElement("data")->SetText(hex(data).c_str());
        auto* spi = commands(doc)->FirstChildElement(); commands(doc)->DeleteChild(spi);
        commands(doc)->DeleteChild(activation(doc));
    });
    rejects([&] { compile_native_retain_config(foreign_nov); }, "Foreign NOV device was adopted");
    check(normalize_native_retain_config(foreign_nov) == foreign_nov, "Foreign NOV object was removed");
    const auto indirect = config(command(99, "ff10000103ee", "Other packed reference"));
    check(compile_native_retain_config(indirect).object_id == 0x03010020, "Packed foreign reference was not reserved");
    const auto ambiguous = config(command(259, "11000103") + command(259, "12000103"));
    rejects([&] { compile_native_retain_config(ambiguous); }, "Ambiguous OP batches were extended");
}
}
int main()
{
    try { cases(); std::cout << "Native retain config ownership tests passed\n"; }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
