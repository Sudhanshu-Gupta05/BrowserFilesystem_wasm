#include <gtest/gtest.h>
#include "../src/cpp/filesystem/FileSystem.hpp"

using namespace wfs;

// ────────────────────────────────────────────────────────────────
// Fixture — fresh FileSystem for every test
// ────────────────────────────────────────────────────────────────
class FsTest : public ::testing::Test {
protected:
    FileSystem fs;
    FsTest() : fs(32, 64) {}
};

// ────────────────────────────────────────────────────────────────
// mkdir / exists / stat
// ────────────────────────────────────────────────────────────────

TEST_F(FsTest, MkdirAndExists) {
    EXPECT_FALSE(fs.exists("/foo"));
    fs.mkdir("/foo");
    EXPECT_TRUE(fs.exists("/foo"));
}

TEST_F(FsTest, MkdirDuplicate) {
    fs.mkdir("/dup");
    EXPECT_THROW(fs.mkdir("/dup"), FileSystemError);
}

TEST_F(FsTest, MkdirMissingParent) {
    EXPECT_THROW(fs.mkdir("/a/b/c"), FileSystemError);
}

TEST_F(FsTest, MkdirP) {
    fs.mkdir_p("/a/b/c/d");
    EXPECT_TRUE(fs.exists("/a/b/c/d"));
}

TEST_F(FsTest, MkdirPIdempotent) {
    fs.mkdir_p("/x/y");
    EXPECT_NO_THROW(fs.mkdir_p("/x/y"));   // already exists — no error
}

TEST_F(FsTest, StatDirectory) {
    fs.mkdir("/mydir");
    auto si = fs.stat("/mydir");
    EXPECT_EQ(si.name, "mydir");
    EXPECT_TRUE(si.is_directory);
    EXPECT_EQ(si.size, 0u);
}

TEST_F(FsTest, StatMissing) {
    EXPECT_THROW(fs.stat("/nope"), FileSystemError);
}

// ────────────────────────────────────────────────────────────────
// rmdir
// ────────────────────────────────────────────────────────────────

TEST_F(FsTest, Rmdir) {
    fs.mkdir("/d");
    fs.rmdir("/d");
    EXPECT_FALSE(fs.exists("/d"));
}

TEST_F(FsTest, RmdirNotEmpty) {
    fs.mkdir("/d");
    fs.mkdir("/d/child");
    EXPECT_THROW(fs.rmdir("/d"), FileSystemError);
}

TEST_F(FsTest, RmdirFile) {
    auto h = fs.open("/f.txt", OpenFlags::create | OpenFlags::write_only);
    fs.close(h);
    EXPECT_THROW(fs.rmdir("/f.txt"), FileSystemError);
}

// ────────────────────────────────────────────────────────────────
// File open / write / read / close
// ────────────────────────────────────────────────────────────────

TEST_F(FsTest, CreateAndWriteRead) {
    auto h = fs.open("/hello.txt",
                     OpenFlags::create | OpenFlags::write_only);
    std::string msg = "Hello, memfs!";
    auto written = fs.write(h, reinterpret_cast<const uint8_t*>(msg.data()), msg.size());
    EXPECT_EQ(written, msg.size());
    fs.close(h);

    auto r = fs.open("/hello.txt", OpenFlags::read_only);
    std::vector<uint8_t> buf(msg.size());
    auto n = fs.read(r, buf.data(), buf.size());
    fs.close(r);

    EXPECT_EQ(n, msg.size());
    EXPECT_EQ(std::string(buf.begin(), buf.end()), msg);
}

TEST_F(FsTest, WriteAll_ReadAll) {
    std::vector<uint8_t> data = {0xDE, 0xAD, 0xBE, 0xEF};
    fs.write_all("/bin.dat", data);
    auto got = fs.read_all("/bin.dat");
    EXPECT_EQ(got, data);
}

TEST_F(FsTest, ReadAllMissing) {
    EXPECT_THROW(fs.read_all("/ghost"), FileSystemError);
}

TEST_F(FsTest, Truncate) {
    fs.write_all("/t.txt", {1,2,3,4,5,6,7,8});
    auto h = fs.open("/t.txt", OpenFlags::read_write);
    fs.truncate(h, 4);
    fs.close(h);
    auto data = fs.read_all("/t.txt");
    EXPECT_EQ(data.size(), 4u);
}

TEST_F(FsTest, OpenTruncateFlag) {
    fs.write_all("/trunc.txt", {1,2,3,4});
    auto h = fs.open("/trunc.txt",
                     OpenFlags::write_only | OpenFlags::truncate);
    fs.close(h);
    EXPECT_EQ(fs.read_all("/trunc.txt").size(), 0u);
}

TEST_F(FsTest, AppendFlag) {
    fs.write_all("/app.txt", {'A','B'});
    auto h = fs.open("/app.txt", OpenFlags::write_only | OpenFlags::append);
    uint8_t c = 'C';
    fs.write(h, &c, 1);
    fs.close(h);
    auto data = fs.read_all("/app.txt");
    ASSERT_EQ(data.size(), 3u);
    EXPECT_EQ(data[2], 'C');
}

TEST_F(FsTest, OpenMissingWithoutCreate) {
    EXPECT_THROW(fs.open("/no.txt", OpenFlags::read_only), FileSystemError);
}

// ────────────────────────────────────────────────────────────────
// Seek / tell
// ────────────────────────────────────────────────────────────────

TEST_F(FsTest, SeekSet) {
    fs.write_all("/s.txt", {0,1,2,3,4,5,6,7});
    auto h = fs.open("/s.txt", OpenFlags::read_only);
    fs.seek(h, 3, 0);   // SEEK_SET
    EXPECT_EQ(fs.tell(h), 3u);
    uint8_t b = 0;
    fs.read(h, &b, 1);
    EXPECT_EQ(b, 3);
    fs.close(h);
}

TEST_F(FsTest, SeekCur) {
    fs.write_all("/sc.txt", {10,20,30,40});
    auto h = fs.open("/sc.txt", OpenFlags::read_only);
    uint8_t b = 0;
    fs.read(h, &b, 1);        // pos = 1
    fs.seek(h, 1, 1);          // SEEK_CUR +1 → pos = 2
    fs.read(h, &b, 1);
    EXPECT_EQ(b, 30);
    fs.close(h);
}

TEST_F(FsTest, SeekEnd) {
    fs.write_all("/se.txt", {5,6,7,8});
    auto h = fs.open("/se.txt", OpenFlags::read_only);
    fs.seek(h, -1, 2);    // SEEK_END -1 → last byte
    uint8_t b = 0;
    fs.read(h, &b, 1);
    EXPECT_EQ(b, 8);
    fs.close(h);
}

// ────────────────────────────────────────────────────────────────
// unlink / rename
// ────────────────────────────────────────────────────────────────

TEST_F(FsTest, Unlink) {
    fs.write_all("/del.txt", {1,2,3});
    EXPECT_TRUE(fs.exists("/del.txt"));
    fs.unlink("/del.txt");
    EXPECT_FALSE(fs.exists("/del.txt"));
}

TEST_F(FsTest, UnlinkDirectory) {
    fs.mkdir("/dir2");
    EXPECT_THROW(fs.unlink("/dir2"), FileSystemError);
}

TEST_F(FsTest, Rename) {
    fs.write_all("/a.txt", {42});
    fs.rename("/a.txt", "/b.txt");
    EXPECT_FALSE(fs.exists("/a.txt"));
    EXPECT_TRUE(fs.exists("/b.txt"));
    EXPECT_EQ(fs.read_all("/b.txt")[0], 42);
}

TEST_F(FsTest, RenameAcrossDirs) {
    fs.mkdir("/src");
    fs.mkdir("/dst");
    fs.write_all("/src/x.txt", {99});
    fs.rename("/src/x.txt", "/dst/x.txt");
    EXPECT_FALSE(fs.exists("/src/x.txt"));
    EXPECT_TRUE(fs.exists("/dst/x.txt"));
}

// ────────────────────────────────────────────────────────────────
// readdir
// ────────────────────────────────────────────────────────────────

TEST_F(FsTest, Readdir) {
    fs.mkdir("/proj");
    fs.write_all("/proj/main.c", {});
    fs.write_all("/proj/util.c", {});
    fs.mkdir("/proj/include");

    auto entries = fs.readdir("/proj");
    EXPECT_EQ(entries.size(), 3u);

    std::set<std::string> names;
    for (auto& e : entries) names.insert(e.name);
    EXPECT_TRUE(names.count("main.c"));
    EXPECT_TRUE(names.count("util.c"));
    EXPECT_TRUE(names.count("include"));
}

TEST_F(FsTest, ReaddirFile) {
    fs.write_all("/file.txt", {});
    EXPECT_THROW(fs.readdir("/file.txt"), FileSystemError);
}

// ────────────────────────────────────────────────────────────────
// Handle limits
// ────────────────────────────────────────────────────────────────

TEST_F(FsTest, TooManyOpenFiles) {
    // FileSystem was created with max_open_files=32
    std::vector<HandleId> handles;
    for (int i = 0; i < 32; ++i) {
        std::string path = "/f" + std::to_string(i) + ".txt";
        handles.push_back(fs.open(path, OpenFlags::create | OpenFlags::write_only));
    }
    EXPECT_THROW(fs.open("/overflow.txt", OpenFlags::create | OpenFlags::write_only),
                 FileSystemError);
    for (auto h : handles) fs.close(h);
}

TEST_F(FsTest, InvalidHandle) {
    EXPECT_THROW(fs.close(9999), FileSystemError);
    EXPECT_THROW(fs.read(9999, nullptr, 0), FileSystemError);
}

// ────────────────────────────────────────────────────────────────
// Watch API
// ────────────────────────────────────────────────────────────────

TEST_F(FsTest, WatchFileCreated) {
    bool fired = false;
    std::string firedPath;
    auto wid = fs.watch("/", [&](WatchEvent ev, const std::string& p) {
        if (ev == WatchEvent::created) { fired = true; firedPath = p; }
    }, true);

    fs.write_all("/watched.txt", {1,2,3});
    EXPECT_TRUE(fired);
    EXPECT_FALSE(firedPath.empty());
    fs.unwatch(wid);
}

TEST_F(FsTest, WatchUnwatchNoCallback) {
    bool fired = false;
    auto wid = fs.watch("/", [&](WatchEvent, const std::string&) { fired = true; }, true);
    fs.unwatch(wid);
    fs.write_all("/silent.txt", {});
    EXPECT_FALSE(fired);
}

// ────────────────────────────────────────────────────────────────
// Diagnostics
// ────────────────────────────────────────────────────────────────

TEST_F(FsTest, DiagnosticsOpenHandles) {
    auto h = fs.open("/diag.txt", OpenFlags::create | OpenFlags::write_only);
    EXPECT_EQ(fs.diagnostics().open_handles, 1u);
    fs.close(h);
    EXPECT_EQ(fs.diagnostics().open_handles, 0u);
}

// ────────────────────────────────────────────────────────────────
// Path normalisation
// ────────────────────────────────────────────────────────────────

TEST_F(FsTest, DotDotPath) {
    fs.mkdir_p("/a/b");
    fs.write_all("/a/b/f.txt", {7});
    // /a/b/../b/f.txt should resolve to /a/b/f.txt
    auto data = fs.read_all("/a/b/../b/f.txt");
    EXPECT_EQ(data[0], 7);
}
