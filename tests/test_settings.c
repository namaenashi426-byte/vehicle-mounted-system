#define _GNU_SOURCE
#include "test_common.h"
#include "services/settings.h"
#include <dirent.h>
#include <errno.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int sync_count = 0;
static int fail_sync_number = 0;
static int fail_rename = 0;
int __real_fsync(int fd);
int __real_rename(const char *old_path, const char *new_path);
int __wrap_fsync(int fd)
{
    ++sync_count;
    if (sync_count == fail_sync_number) { errno = EIO; return -1; }
    return __real_fsync(fd);
}
int __wrap_rename(const char *old_path, const char *new_path)
{
    if (fail_rename) { errno = EACCES; return -1; }
    return __real_rename(old_path, new_path);
}

static void write_text(const char *path, const char *text)
{
    FILE *fp = fopen(path, "w");
    CHECK(fp != NULL);
    CHECK(fputs(text, fp) >= 0);
    CHECK(fclose(fp) == 0);
}

static void read_text(const char *path, char *text, size_t capacity)
{
    FILE *fp = fopen(path, "r");
    CHECK(fp != NULL);
    const size_t length = fread(text, 1, capacity - 1, fp);
    text[length] = '\0';
    CHECK(!ferror(fp));
    CHECK(fclose(fp) == 0);
}

static void no_temporary_files(const char *directory)
{
    DIR *dir = opendir(directory);
    CHECK(dir != NULL);
    struct dirent *entry;
    while ((entry = readdir(dir)) != NULL) {
        CHECK(strstr(entry->d_name, ".tmp.") == NULL);
    }
    CHECK(closedir(dir) == 0);
}

int main(void)
{
    /* /tmp 下独占目录只属于本测试，既不读取也不写入板端 /opt/vehicle。 */
    char directory[] = "/tmp/vehicle-settings-review-XXXXXX";
    CHECK(mkdtemp(directory) != NULL);
    char path[256];
    snprintf(path, sizeof(path), "%s/settings.conf", directory);
    Settings settings;
    CHECK(settings_load(&settings, path) == 0);
    CHECK(access(path, F_OK) != 0 && settings.volume_headphone == 80);
    settings.volume_headphone = 65;
    settings.brightness = 60;
    CHECK(settings_save(&settings, path) == 0);
    Settings loaded;
    CHECK(settings_load(&loaded, path) == 1);
    CHECK(loaded.volume_headphone == 65 && loaded.volume_playback == 100 &&
          loaded.volume_speaker == DEFAULT_VOLUME && loaded.brightness == 60 && loaded.units_speed == 1);

    /* 联动迁移在首次应用音量前显式执行，load 不偷偷丢掉旧文件的独立设置。 */
    Settings linked = loaded;
    CHECK(settings_link_output_volumes(&linked) == 65);
    CHECK(linked.volume_headphone == 65 && linked.volume_speaker == 65);
    linked.volume_headphone = 90; linked.volume_speaker = 20;
    CHECK(settings_link_output_volumes(&linked) == 20 && linked.volume_headphone == 20);
    linked.volume_headphone = linked.volume_speaker = 0;
    CHECK(settings_link_output_volumes(&linked) == 0);
    linked.volume_headphone = linked.volume_speaker = 100;
    CHECK(settings_link_output_volumes(&linked) == 100);
    linked.volume_speaker = 101;
    CHECK(settings_link_output_volumes(&linked) == -1 && linked.volume_speaker == 101);
    CHECK(settings_link_output_volumes(NULL) == -1);

    write_text(path, "volume=33\r\nbrightness=52\r\nunits_speed=0\r\n");
    CHECK(settings_load(&loaded, path) == 1);
    CHECK(loaded.volume_headphone == 33 && loaded.brightness == 52 && loaded.units_speed == 0);
    write_text(path, "volume_headphone=44\nvolume=12\n");
    CHECK(settings_load(&loaded, path) == 1 && loaded.volume_headphone == 44);
    write_text(path, "volume=12\nvolume_headphone=44\n");
    CHECK(settings_load(&loaded, path) == 1 && loaded.volume_headphone == 44);
    write_text(path, "volume_headphone=101\nbrightness=oops\nunits_speed=2\nvolume=23\n");
    CHECK(settings_load(&loaded, path) == 1);
    CHECK(loaded.volume_headphone == 23 && loaded.brightness == DEFAULT_BRIGHTNESS && loaded.units_speed == 1);

    CHECK(chmod(path, 0640) == 0);
    CHECK(settings_save(&settings, path) == 0);
    struct stat metadata;
    CHECK(stat(path, &metadata) == 0 && (metadata.st_mode & 0777) == 0640);
    char original[1024], actual[1024];
    read_text(path, original, sizeof(original));
    settings.volume_headphone = 77;

    /* 文件同步失败发生在 rename 之前：旧文件必须逐字节保留，临时文件须回收。 */
    sync_count = 0;
    fail_sync_number = 1;
    CHECK(settings_save(&settings, path) == -1 && errno == EIO);
    fail_sync_number = 0;
    read_text(path, actual, sizeof(actual));
    CHECK(strcmp(original, actual) == 0);
    no_temporary_files(directory);

    fail_rename = 1;
    CHECK(settings_save(&settings, path) == -1 && errno == EACCES);
    fail_rename = 0;
    read_text(path, actual, sizeof(actual));
    CHECK(strcmp(original, actual) == 0);
    no_temporary_files(directory);

    /* 第二次 fsync 是目录：失败时新版已可见，但函数须报告持久化未确认。 */
    sync_count = 0;
    fail_sync_number = 2;
    CHECK(settings_save(&settings, path) == -1 && errno == EIO);
    fail_sync_number = 0;
    CHECK(settings_load(&loaded, path) == 1 && loaded.volume_headphone == 77);
    no_temporary_files(directory);

    settings.volume_headphone = 101;
    CHECK(settings_save(&settings, path) == -1 && errno == EINVAL);
    CHECK(settings_load(&loaded, path) == 1 && loaded.volume_headphone == 77);
    char missing[256];
    snprintf(missing, sizeof(missing), "%s/absent/settings.conf", directory);
    CHECK(settings_load(&loaded, missing) == 0 && access(missing, F_OK) != 0);
    CHECK(settings_save(&loaded, missing) == -1);
    CHECK(settings_load(NULL, path) == -1);
    CHECK(settings_save(&loaded, NULL) == -1);
    CHECK(unlink(path) == 0 && rmdir(directory) == 0);
    printf("PASS settings: %d checks; file-sync/rename/directory-sync failures covered\n", checks);
    return 0;
}
