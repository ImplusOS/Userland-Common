#include "Language.h"
#include "FM_Download.h"

#include <stdio.h>
#include <string.h>

#include "File.h"
#include "Http.h"

typedef struct {
    int32_t             file;
    bool                full;
    archive_progress_t *progress;
    void              (*tell)(bool);
} target_t;

static bool keep(void *context, const uint8_t *data, uint32_t size, uint64_t length)
{
    target_t *t = context;
    (void)length;
    for (uint32_t done = 0u; done < size;) {
        const int64_t wrote = file_write(t->file, data + done, size - done);
        if (wrote <= 0) {
            t->full = true;
            return false;
        }
        done += (uint32_t)wrote;
    }
    t->progress->bytes += size;
    t->tell(false);
    return true;
}

static const char *reason(http_result_t result)
{
    switch (result) {
    case HTTP_BAD_ADDRESS: return TR("アドレスの書き方が正しくありません。");
    case HTTP_NO_HOST:     return TR("サーバーが見つかりません。");
    case HTTP_NO_ANSWER:   return TR("サーバーから応答がありません。");
    case HTTP_NOT_TRUSTED: return TR("サーバーの証明書を信頼できないため、中止しました。");
    case HTTP_NO_SECURITY: return TR("安全な接続を作れませんでした。");
    case HTTP_NO_MEMORY:   return TR("メモリが足りません");
    case HTTP_STOPPED:     return TR("書き込めません");
    default:               return TR("ダウンロードが途中で切れました。");
    }
}

bool download(const char *url, const char *path, archive_progress_t *progress, void (*tell)(bool))
{
    const char *name = strrchr(path, '/');
    target_t t = {.file = file_creat(path), .progress = progress, .tell = tell};
    int status = 0;
    snprintf(progress->current, sizeof(progress->current), "%s", name != NULL ? name + 1 : path);
    tell(true);
    if (t.file < 0) {
        snprintf(progress->error, sizeof(progress->error), "%s", TR("作成できません"));
        return false;
    }
    const http_result_t result = http_get(url, keep, &t, &status);
    const bool closed = file_close(t.file) >= 0;
    if (result == HTTP_OK && closed) {
        progress->items = 1u;
        return true;
    }
    (void)file_unlink(path);
    if (result == HTTP_REFUSED) {
        snprintf(progress->error, sizeof(progress->error),
                 TR("サーバーがファイルを返しませんでした (%d)。"), status);
    } else {
        snprintf(progress->error, sizeof(progress->error), "%s",
                 result == HTTP_OK ? TR("書き込めません") : reason(result));
    }
    return false;
}
