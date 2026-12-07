// A small stand-in for the three `xrandr` monitor commands that the tests
// use, so the two-monitor test (tst_screens) needs nothing beyond what the
// build already has: libxcb (Qt's own X11 support uses it), no xrandr program
// (package x11-xserver-utils) on the machine.
//
//   vp_xrandr --listmonitors
//   vp_xrandr --setmonitor NAME W/MMWxH/MMH+X+Y OUTPUT|none
//   vp_xrandr --delmonitor NAME
//
// Same arguments and exit codes as xrandr's (0 on success), for the X
// display in $DISPLAY. RandR 1.5 requests, sent raw over libxcb, as the
// libxcb-randr headers aren't installed everywhere. tests/tools/with-xvfb.sh
// and tst_screens run it when CMake hands them its path in VP_XRANDR, and
// fall back to `xrandr` otherwise.

#include <xcb/xcb.h>
#include <xcb/xcbext.h>
#include <sys/uio.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

xcb_extension_t randrExtension = {"RANDR", 0};

enum : uint8_t {
    kQueryVersion = 0,
    kGetOutputInfo = 9,
    kGetScreenResourcesCurrent = 25,
    kGetMonitors = 42,
    kSetMonitor = 43,
    kDeleteMonitor = 44,
};

xcb_connection_t *conn = nullptr;
xcb_window_t root = 0;

void put16(std::vector<uint8_t> &b, uint16_t v)
{
    uint8_t s[2];
    std::memcpy(s, &v, 2);
    b.insert(b.end(), s, s + 2);
}

void put32(std::vector<uint8_t> &b, uint32_t v)
{
    uint8_t s[4];
    std::memcpy(s, &v, 4);
    b.insert(b.end(), s, s + 4);
}

uint16_t get16(const uint8_t *p)
{
    uint16_t v;
    std::memcpy(&v, p, 2);
    return v;
}

uint32_t get32(const uint8_t *p)
{
    uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}

/// Sends one RandR request. `body` is everything after the 4-byte header.
/// Returns its sequence number.
unsigned send(uint8_t minor, const std::vector<uint8_t> &body, bool isVoid)
{
    std::vector<uint8_t> req(4, 0); // major opcode, minor, length: xcb fills them
    req.insert(req.end(), body.begin(), body.end());
    while (req.size() % 4)
        req.push_back(0);
    struct iovec parts[3]; // xcb_send_request may use parts[-2] and parts[-1]
    parts[2].iov_base = req.data();
    parts[2].iov_len = req.size();
    xcb_protocol_request_t info = {1, &randrExtension, minor, uint8_t(isVoid ? 1 : 0)};
    return xcb_send_request(conn, XCB_REQUEST_CHECKED, parts + 2, &info);
}

/// The reply as raw bytes (32-byte header first), or empty on an X error.
std::vector<uint8_t> reply(unsigned sequence)
{
    xcb_generic_error_t *error = nullptr;
    void *r = xcb_wait_for_reply(conn, sequence, &error);
    if (!r) {
        if (error)
            std::fprintf(stderr, "vp_xrandr: X error %d\n", int(error->error_code));
        std::free(error);
        return {};
    }
    const auto *bytes = static_cast<const uint8_t *>(r);
    const size_t size = 32 + 4 * size_t(get32(bytes + 4));
    std::vector<uint8_t> out(bytes, bytes + size);
    std::free(r);
    return out;
}

bool check(unsigned sequence)
{
    xcb_void_cookie_t cookie = {sequence};
    xcb_generic_error_t *error = xcb_request_check(conn, cookie);
    if (error) {
        std::fprintf(stderr, "vp_xrandr: X error %d\n", int(error->error_code));
        std::free(error);
        return false;
    }
    return true;
}

xcb_atom_t atom(const std::string &name)
{
    xcb_intern_atom_reply_t *r =
        xcb_intern_atom_reply(conn, xcb_intern_atom(conn, 0, uint16_t(name.size()), name.c_str()), nullptr);
    if (!r)
        return XCB_ATOM_NONE;
    const xcb_atom_t a = r->atom;
    std::free(r);
    return a;
}

std::string atomName(xcb_atom_t a)
{
    xcb_get_atom_name_reply_t *r = xcb_get_atom_name_reply(conn, xcb_get_atom_name(conn, a), nullptr);
    if (!r)
        return "?";
    std::string name(xcb_get_atom_name_name(r), size_t(xcb_get_atom_name_name_length(r)));
    std::free(r);
    return name;
}

/// The output called `name` (as `xrandr` lists it), or 0 if there is none.
uint32_t findOutput(const std::string &name)
{
    std::vector<uint8_t> body;
    put32(body, root);
    const std::vector<uint8_t> res = reply(send(kGetScreenResourcesCurrent, body, false));
    if (res.empty())
        return 0;
    const uint32_t timestamp = get32(res.data() + 12);
    const uint16_t crtcs = get16(res.data() + 16);
    const uint16_t outputs = get16(res.data() + 18);
    for (uint16_t i = 0; i < outputs; ++i) {
        const size_t at = 32 + 4 * size_t(crtcs) + 4 * size_t(i);
        if (at + 4 > res.size())
            return 0;
        const uint32_t output = get32(res.data() + at);
        std::vector<uint8_t> q;
        put32(q, output);
        put32(q, timestamp);
        const std::vector<uint8_t> info = reply(send(kGetOutputInfo, q, false));
        if (info.size() < 36)
            continue;
        const size_t skip = 4 * (size_t(get16(info.data() + 26)) + get16(info.data() + 28) + get16(info.data() + 32));
        const uint16_t nameLength = get16(info.data() + 34);
        if (36 + skip + nameLength > info.size())
            continue;
        if (std::string(reinterpret_cast<const char *>(info.data() + 36 + skip), nameLength) == name)
            return output;
    }
    return 0;
}

int listMonitors()
{
    std::vector<uint8_t> body;
    put32(body, root);
    body.push_back(0); // get_active: no, all of them
    body.insert(body.end(), 3, 0);
    const std::vector<uint8_t> r = reply(send(kGetMonitors, body, false));
    if (r.size() < 32)
        return 1;
    const uint32_t count = get32(r.data() + 12);
    std::printf("Monitors: %u\n", count);
    size_t at = 32;
    for (uint32_t i = 0; i < count && at + 24 <= r.size(); ++i) {
        const uint8_t *m = r.data() + at;
        std::printf(" %u: %s%s %u/%ux%u/%u+%d+%d\n", i, m[4] ? "*" : "", atomName(get32(m)).c_str(),
                    get16(m + 12), get32(m + 16), get16(m + 14), get32(m + 20), int(int16_t(get16(m + 8))),
                    int(int16_t(get16(m + 10))));
        at += 24 + 4 * size_t(get16(m + 6));
    }
    return 0;
}

int setMonitor(std::string name, const std::string &geometry, const std::string &outputName)
{
    // As xrandr: a name starting with '*' makes the monitor primary.
    bool primary = false;
    if (!name.empty() && name[0] == '*') {
        primary = true;
        name.erase(0, 1);
    }
    unsigned w = 0, wmm = 0, h = 0, hmm = 0;
    int x = 0, y = 0;
    char end = 0;
    if (std::sscanf(geometry.c_str(), "%u/%ux%u/%u%d%d%c", &w, &wmm, &h, &hmm, &x, &y, &end) != 6) {
        std::fprintf(stderr, "vp_xrandr: bad geometry %s (want W/MMWxH/MMH+X+Y)\n", geometry.c_str());
        return 1;
    }
    std::vector<uint32_t> outputs;
    if (outputName != "none") {
        const uint32_t output = findOutput(outputName);
        if (!output) {
            std::fprintf(stderr, "vp_xrandr: no output called %s\n", outputName.c_str());
            return 1;
        }
        outputs.push_back(output);
    }
    std::vector<uint8_t> body;
    put32(body, root);
    put32(body, atom(name));
    body.push_back(primary ? 1 : 0);
    body.push_back(0); // automatic
    put16(body, uint16_t(outputs.size()));
    put16(body, uint16_t(int16_t(x)));
    put16(body, uint16_t(int16_t(y)));
    put16(body, uint16_t(w));
    put16(body, uint16_t(h));
    put32(body, wmm);
    put32(body, hmm);
    for (uint32_t o : outputs)
        put32(body, o);
    return check(send(kSetMonitor, body, true)) ? 0 : 1;
}

int deleteMonitor(const std::string &name)
{
    std::vector<uint8_t> body;
    put32(body, root);
    put32(body, atom(name));
    return check(send(kDeleteMonitor, body, true)) ? 0 : 1;
}

int usage()
{
    std::fprintf(stderr, "usage: vp_xrandr --listmonitors\n"
                         "       vp_xrandr --setmonitor NAME W/MMWxH/MMH+X+Y OUTPUT|none\n"
                         "       vp_xrandr --delmonitor NAME\n");
    return 2;
}

} // namespace

int main(int argc, char **argv)
{
    const std::vector<std::string> args(argv + 1, argv + argc);
    if (args.empty())
        return usage();
    int screenNumber = 0;
    conn = xcb_connect(nullptr, &screenNumber);
    if (xcb_connection_has_error(conn)) {
        std::fprintf(stderr, "vp_xrandr: can't open display %s\n", std::getenv("DISPLAY") ? std::getenv("DISPLAY") : "");
        return 1;
    }
    xcb_screen_iterator_t it = xcb_setup_roots_iterator(xcb_get_setup(conn));
    for (int i = 0; i < screenNumber && it.rem; ++i)
        xcb_screen_next(&it);
    if (!it.rem) {
        std::fprintf(stderr, "vp_xrandr: screen %d does not exist\n", screenNumber);
        xcb_disconnect(conn);
        return 1;
    }
    root = it.data->root;

    // RandR 1.5 is what has monitors; ask for it as xrandr does.
    std::vector<uint8_t> version;
    put32(version, 1);
    put32(version, 5);
    const std::vector<uint8_t> v = reply(send(kQueryVersion, version, false));
    if (v.size() < 16 || get32(v.data() + 8) < 1 || (get32(v.data() + 8) == 1 && get32(v.data() + 12) < 5)) {
        std::fprintf(stderr, "vp_xrandr: the X server has no RandR 1.5 (monitors)\n");
        xcb_disconnect(conn);
        return 1;
    }

    int result = 0;
    if (args[0] == "--listmonitors" && args.size() == 1)
        result = listMonitors();
    else if (args[0] == "--setmonitor" && args.size() == 4)
        result = setMonitor(args[1], args[2], args[3]);
    else if (args[0] == "--delmonitor" && args.size() == 2)
        result = deleteMonitor(args[1]);
    else
        result = usage();
    xcb_disconnect(conn);
    return result;
}
