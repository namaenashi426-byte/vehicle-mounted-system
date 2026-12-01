/* GGA 解析：校验 -> 按逗号保留空字段 -> 转换/检查数值 -> 输出 GpsFix。
 * 从 nmea_parse_gga 进入；解析成功后仍须用 valid 判断是否有定位。 */
#include "services/nmea.h"
#include <string.h>
#include <stdlib.h>
#include <ctype.h>    // isxdigit()
#include <errno.h>
#include <math.h>     // isfinite：先拒绝 NaN/无穷，再进行浮点到整数转换

// $GPGGA,123519,4807.038,N,01131.000,E,1,08,0.9,545.4,M,46.9,M,,*47

/* token 指向 '*'：对 '$' 与 '*' 之间的字节 XOR，与星号后两位十六进制值比较。
 * 返回 0 表示匹配，-1 表示格式或校验错误。 */
static int check_sum(const char *sentence, const char *token)
{
    /*参数合法检验*/
    if(sentence == NULL || token == NULL) return -1;
    if(token[0] != '*') return -1;                             // 保证 token 以 '*' 开头
    if(token[1] == '\0' || token[2] == '\0') return -1;        // 保证 '*' 后至少有2位字符
    if(isxdigit((unsigned char) token[1]) == 0 || 
    isxdigit((unsigned char) token[2]) == 0){                  // 保证这2位字符为16进制字符
        return -1;
    }

    /*校验位格式检验*/
    char* fail = NULL;
    unsigned char check = strtol(token + 1, &fail, 16);    // token 恰对应 '*' 位置，要加 1
    if(fail != token + 3){                                 // 如果 '*' 后不止2位16进制数字
        return -1;
    }

    unsigned char sum = 0x00;                              // 单字节2位16进制数
    for(const char* p = sentence + 1; p < token; p++){
        sum ^= (unsigned char)*p;                          // 逐字符按位异或
    }

    return (sum == check) ? 0: -1;
}

/* 度分转十进制度，如 4807.038 -> 48 + 7.038/60；正负号由方向字段另行处理。 */
static int transform_lat_and_lon(double value, double *out)
{
    /* 原始度分值先限制在地理坐标范围附近，避免超大值转 int 溢出。
     * 纬度/经度各自的最终范围仍由解析器末尾分别检查。 */
    if (!isfinite(value) || value < 0 || value >= 18060.0) return -1;

    int degrees = (int)(value / 100.0);
    double minutes = value - degrees * 100.0;

    if (minutes < 0.0 || minutes >= 60.0) {
        return -1;
    }

    *out = degrees + minutes / 60.0;
    return 0;
}

/* 接收 hhmmss[.小数秒]，整秒与毫秒分存；不能用 strtoll 直接解析含小数点的整段。 */
static int parse_utc_time(const char *text, long long *utc_time, int *millisecond_out)
{
    if (text[0] == '\0') return 0;    // 无定位报文允许尚未取得时间

    const size_t len = strlen(text);
    if (len < 6) return -1;
    long long hhmmss = 0;
    for (size_t i = 0; i < 6; ++i) {
        if (!isdigit((unsigned char)text[i])) return -1;
        hhmmss = hhmmss * 10 + (text[i] - '0');
    }
    const int hour = (int)(hhmmss / 10000);
    const int minute = (int)(hhmmss / 100 % 100);
    const int second = (int)(hhmmss % 100);
    if (hour > 23 || minute > 59 || second > 60) return -1; // 60 留给闰秒

    int millisecond = 0;
    if (len > 6) {
        if (text[6] != '.' || len == 7) return -1;
        int place = 100;
        for (size_t i = 7; i < len; ++i) {
            if (!isdigit((unsigned char)text[i])) return -1;
            if (place > 0) {
                millisecond += (text[i] - '0') * place;
                place /= 10;         // 超过毫秒的精度截断，不四舍五入跨秒
            }
        }
    }
    *utc_time = hhmmss;
    *millisecond_out = millisecond;
    return 0;
}

/*
 * 按逗号取一个字段，保留空字段；strtok 会跳过空字段，导致 GGA 编号错位。
 *
 * 参数：cursor 推进读取位置，不改输入字符；next_field 接收字段，容量含末尾 '\0'。
 * 返回：1 本次取得字段（含空字段）；0 已读完；-1 参数或容量错误。
 */
static int field_split(char** cursor, char* next_field, size_t max_field_size)
{
    if(next_field == NULL || max_field_size == 0)return -1;
    memset(next_field, 0, max_field_size);    // 清空缓冲区
    if(cursor == NULL)return -1;

    if(*cursor == NULL){
        return 0;
    }

    /*按逗号切分*/
    size_t len = 0;    // 记录分割字段的有效字符个数
    char* start = *cursor;
    char* end = strchr(start, ',');
    if(end == NULL){
        /*找不到逗号（可能为最后一个字段）*/
        len = strlen(start);
        if(len + 1 > max_field_size) return -1;    // 越界判断
        memcpy(next_field, start, len + 1);
    }
    else{
        /*得到逗号及其之后字段*/
        len = end -start;
        if(len >= max_field_size) return -1;    // 越界判断
        memcpy(next_field, start, len);         // 字符串复制
        next_field[len] = '\0';                 // 手动加终止符
    }
    
    /*改变*cursor指向*/
    if(end != NULL){
        *cursor = end + 1;    // 跳过逗号
    }
    else{
        *cursor = NULL;       // 置空表示切分完毕
    }
    
    return 1;
}

/* 内部解析只写临时对象；公开入口在整句成功后才向调用者提交结果。 */
static int parse_gga_fields(const char *sentence, GpsFix *out)
{
    /*空指针返回*/
    if(out == NULL)return -1;
    memset(out, 0, sizeof(*out));     // 清空结构体，即清除上轮调用留下的垃圾值
    if(sentence == NULL)return -1;    // 和第一条分开写是为了防止 out 没被正确清空

    /*首字符及校验段匹配*/
    char* start = strchr(sentence, '*');
    if(sentence[0] != '$' || start == NULL){
        out->valid = 0;
        return -1;
    }

    /*检查校验和*/
    if(check_sum(sentence, start)){
        out->valid = 0;
        return -1;
    }

    /* my_sentence 保留分配起点供 free；ptr_my_sentence 随分割前移，不能用它释放内存。 */
    char* my_sentence = malloc(strlen(sentence) + 1);    // 申请一块可写内存拷贝字符串
    if(my_sentence == NULL){
        out->valid = 0;
        return -1;
    }
    strcpy(my_sentence, sentence);
    char* ptr_my_sentence = my_sentence;    // 用 ptr_my_sentence 访问和操作内容，my_sentence 负责释放

    /*首次切分报文，检测是否为GGA报文*/
    char buffer[32];                                                // 分配一块 32 字节的缓冲区，用来存切分结果
    size_t size_buffer = sizeof(buffer);
    int rc = field_split(&ptr_my_sentence, buffer, size_buffer);    // 手写切分函数
    if(rc != 1 || strlen(buffer) != 6 || strcmp(buffer + 3, "GGA") != 0){
        out->valid = 0;
        free(my_sentence);
        return -1;
    }

    /* 字段编号：0 类型（已处理），1 时间，2/3 纬度/方向，
     *           4/5 经度/方向，6 质量，7 卫星数。 */
    int field_count = 0;                     // 实际解析出的报文段数
    int lat_missing = 0, lon_missing = 0;    // 经纬度空字段标志位（表示无定位）
    for(int i = 1;; i++){
        rc = field_split(&ptr_my_sentence, buffer, size_buffer);
        if(rc < 0){
            out->valid = 0;
            free(my_sentence);
            return -1;
        }
        if(rc == 0) break;
        char* fail = NULL;
        field_count = i;

        if(i == 1) {
            if (parse_utc_time(buffer, &out->utc_time,
                               &out->utc_millisecond) != 0) {
                free(my_sentence);
                return -1;
            }
        }

        if(i == 2) {
            if(buffer[0] == '\0'){
                lat_missing = 1;
            }
            else{
                /* 清 errno 后转换，用 fail 拒绝多余尾字符，并检查数值范围。 */
                errno = 0;
                out->lat = strtod(buffer, &fail);
                if(errno == ERANGE || fail == buffer || *fail != '\0' ||
                   transform_lat_and_lon(out->lat, &out->lat) != 0)
                {
                    out->valid = 0;
                    free(my_sentence);
                    return -1;
                }
            }
        }

        if(i == 3) {
            if(!lat_missing){
                if (strcmp(buffer, "N") == 0) out->lat = out->lat;
                else if (strcmp(buffer, "S") == 0) out->lat = -out->lat;
                else {
                    out->valid = 0;
                    free(my_sentence);
                    return -1;
                }
            }
        }

        if(i == 4) {
            if(buffer[0] == '\0'){
                lon_missing = 1;
            }
            else{
                errno = 0;
                out->lon = strtod(buffer, &fail);
                if(errno == ERANGE || fail == buffer || *fail != '\0' ||
                   transform_lat_and_lon(out->lon, &out->lon) != 0)
                {
                    out->valid = 0;
                    free(my_sentence);
                    return -1;
                }
            }
        }

        if(i == 5) {
            if(!lon_missing){
                if (strcmp(buffer, "E") == 0) out->lon = out->lon;
                else if (strcmp(buffer, "W") == 0) out->lon = -out->lon;
                else {
                    out->valid = 0;
                    free(my_sentence);
                    return -1;
                }
            }
        }

        if(i == 6) {
            errno = 0;
            long quality = strtol(buffer, &fail, 10);
            if(errno == ERANGE || fail == buffer || *fail != '\0' || quality < 0 || quality > 8)
            {
                out->valid = 0;
                free(my_sentence);
                return -1;
            }
            out->fix_quality = (int)quality; // 先验证 long，再缩窄到 int
        }
        
        if(i == 7) {
            errno = 0;
            long satellites = strtol(buffer, &fail, 10);
            if(errno == ERANGE || fail == buffer || *fail != '\0' || satellites < 0 || satellites > 99)
            {
                out->valid = 0;
                free(my_sentence);
                return -1;
            }
            out->satellites = (int)satellites;
        }

        if(i == 8) {
            if (buffer[0] != '\0') {
                errno = 0;
                out->hdop = strtod(buffer, &fail);
                if (errno == ERANGE || fail == buffer || *fail != '\0' ||
                    !isfinite(out->hdop) || out->hdop < 0) {
                    out->valid = 0;
                    free(my_sentence);
                    return -1;
                }
            }
        }
    }

    /*报文段数不应小于7*/
    if(field_count < 7){
        out->valid = 0;
        free(my_sentence);
        return -1;
    }

    /*有定位却无经纬度值*/
    if(out->fix_quality > 0 && (lat_missing || lon_missing)){
        out->valid = 0;
        free(my_sentence);
        return -1;
    }

    /*范围校验*/
    if (out->lat < -90.0 || out->lat > 90.0) {
        out->valid = 0;
        free(my_sentence);
        return -1;
    }
    if (out->lon < -180.0 || out->lon > 180.0) {
        out->valid = 0;
        free(my_sentence);
        return -1;
    }
    if (out->fix_quality < 0 || out->fix_quality > 8) {
        out->valid = 0;
        free(my_sentence);
        return -1;
    }
    if (out->satellites < 0 || out->satellites > 99) {
        out->valid = 0;
        free(my_sentence);
        return -1;
    }

    /*解析完成*/
    out->valid = (out->fix_quality > 0);
    free(my_sentence);
    return 0;
}

int nmea_parse_gga(const char *sentence, GpsFix *out)
{
    /* 先清输出，整句成功后再复制 parsed，避免失败时留下半份坐标。 */
    if (out == NULL) return -1;
    memset(out, 0, sizeof(*out));
    if (sentence == NULL) return -1;

    GpsFix parsed;
    if (parse_gga_fields(sentence, &parsed) != 0) return -1;
    *out = parsed;                    // 成功才提交，错误不会留下半句坐标
    return 0;
}

/* RMC 日期 ddmmyy，只做日历合法性检查；不做时区换算。 */
static int parse_rmc_date(const char *text, GpsRmc *out)
{
    if (strlen(text) != 6) return -1;
    for (int i = 0; i < 6; ++i) {
        if (!isdigit((unsigned char)text[i])) return -1;
    }
    const int day = (text[0] - '0') * 10 + (text[1] - '0');
    const int month = (text[2] - '0') * 10 + (text[3] - '0');
    const int yy = (text[4] - '0') * 10 + (text[5] - '0');
    if (month < 1 || month > 12 || day < 1) return -1;

    static const int days_in_month[] = {
        31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31
    };
    const int year = 2000 + yy;
    const int leap = (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
    const int max_day = days_in_month[month - 1] + (month == 2 && leap ? 1 : 0);
    if (day > max_day) return -1;

    out->year = year;
    out->month = month;
    out->day = day;
    return 0;
}

static int parse_rmc_fields(const char *sentence, GpsRmc *out)
{
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    if (!sentence) return -1;

    char* star = strchr(sentence, '*');
    if (sentence[0] != '$' || star == NULL) return -1;
    if (check_sum(sentence, star) != 0) return -1;

    char* copy = malloc(strlen(sentence) + 1);
    if (!copy) return -1;
    strcpy(copy, sentence);
    char* cursor = copy;

    char buffer[32];
    int rc = field_split(&cursor, buffer, sizeof(buffer));
    if (rc != 1 || strlen(buffer) != 6 || strcmp(buffer + 3, "RMC") != 0) {
        free(copy);
        return -1;
    }

    int field_count = 0;
    int lat_negative = 0;
    int lon_negative = 0;
    int have_lat = 0;
    int have_lon = 0;
    char status = '\0';
    for (int i = 1; ; ++i) {
        rc = field_split(&cursor, buffer, sizeof(buffer));
        if (rc < 0) {
            free(copy);
            return -1;
        }
        if (rc == 0) break;
        field_count = i;

        if (i == 1) {
            if (parse_utc_time(buffer, &out->utc_time,
                               &out->utc_millisecond) != 0) {
                free(copy);
                return -1;
            }
        } else if (i == 2) {
            if (buffer[0] != 'A' && buffer[0] != 'V') {
                free(copy);
                return -1;
            }
            status = buffer[0];
        } else if (i == 3) {
            if (buffer[0] != '\0') {
                char* fail = NULL;
                errno = 0;
                double value = strtod(buffer, &fail);
                if (errno == ERANGE || fail == buffer || *fail != '\0' ||
                    !isfinite(value) || transform_lat_and_lon(value, &out->lat) != 0) {
                    free(copy);
                    return -1;
                }
                have_lat = 1;
            }
        } else if (i == 4) {
            if (buffer[0] == 'S') lat_negative = 1;
            else if (buffer[0] != 'N' && buffer[0] != '\0') {
                free(copy);
                return -1;
            }
        } else if (i == 5) {
            if (buffer[0] != '\0') {
                char* fail = NULL;
                errno = 0;
                double value = strtod(buffer, &fail);
                if (errno == ERANGE || fail == buffer || *fail != '\0' ||
                    !isfinite(value) || transform_lat_and_lon(value, &out->lon) != 0) {
                    free(copy);
                    return -1;
                }
                have_lon = 1;
            }
        } else if (i == 6) {
            if (buffer[0] == 'W') lon_negative = 1;
            else if (buffer[0] != 'E' && buffer[0] != '\0') {
                free(copy);
                return -1;
            }
        } else if (i == 7) {
            if (buffer[0] != '\0') {
                char* fail = NULL;
                errno = 0;
                out->speed_knots = strtod(buffer, &fail);
                if (errno == ERANGE || fail == buffer || *fail != '\0' ||
                    !isfinite(out->speed_knots) || out->speed_knots < 0) {
                    free(copy);
                    return -1;
                }
            }
        } else if (i == 8) {
            if (buffer[0] != '\0') {
                char* fail = NULL;
                errno = 0;
                out->course_deg = strtod(buffer, &fail);
                if (errno == ERANGE || fail == buffer || *fail != '\0' ||
                    !isfinite(out->course_deg) ||
                    out->course_deg < 0 || out->course_deg > 360) {
                    free(copy);
                    return -1;
                }
            }
        } else if (i == 9) {
            if (buffer[0] != '\0' && parse_rmc_date(buffer, out) != 0) {
                free(copy);
                return -1;
            }
        }
    }
    free(copy);

    if (field_count < 9) return -1;
    if (status == '\0') return -1;
    if (status == 'A' && (!have_lat || !have_lon)) return -1;
    if (have_lat && lat_negative) out->lat = -out->lat;
    if (have_lon && lon_negative) out->lon = -out->lon;
    if (out->lat < -90.0 || out->lat > 90.0 ||
        out->lon < -180.0 || out->lon > 180.0) return -1;

    out->valid = (status == 'A');
    return 0;
}

int nmea_parse_rmc(const char *sentence, GpsRmc *out)
{
    if (!out) return -1;
    memset(out, 0, sizeof(*out));
    if (!sentence) return -1;

    GpsRmc parsed;
    if (parse_rmc_fields(sentence, &parsed) != 0) return -1;
    *out = parsed;
    return 0;
}
