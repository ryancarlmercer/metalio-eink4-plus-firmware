/*
 * Get books > From your phone: a small web page, served by the reader on the Wi-Fi it is on, to send books,
 * notes, sleep pictures and flashcards from a phone or computer. Nothing goes through the internet.
 *
 * Wi-Fi needs the framebuffer's RAM, so nothing can be drawn while the page is up, yet the address to show is
 * known only once connected. So: connect, note the address, disconnect, draw it (with a QR code), connect again
 * and serve. If the router hands out another address the second time, the screen is drawn again.
 *
 * The address ends in a 4-digit number that is new each time. Without it the page isn't served, so others on the
 * same Wi-Fi, or a web page open on the phone, can't put files on the card. The page can only add: it can't
 * read or delete anything, and only a flashcard deck can be replaced.
 */
#include "esp_http_server.h"
#include "esp_random.h"
#include "phone.h"
#define PH_IDLE_S 600                                      /* stop after this long without a request */
#define PH_NAMES  8
static struct {
    char code[8], names[PH_NAMES][BOOK_NAME_MAX];
    int books, notes, pics, decks, wrong;
    volatile bool stop;
    volatile int64_t last;
} *s_ph;

static const char s_ph_page[] =
    "<!doctype html><html lang=en><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'>"
    "<title>Send to the reader</title><style>"
    ":root{color-scheme:light dark}body{font:18px/1.5 system-ui,sans-serif;max-width:34em;margin:0 auto;padding:20px}"
    "h1{font-size:1.5em}h2{font-size:1.15em;margin-top:2em}button,.b{display:block;width:100%;box-sizing:border-box;padding:16px;"
    "font:inherit;font-weight:600;text-align:center;border:2px solid;border-radius:10px;background:none;color:inherit;cursor:pointer}"
    "input[type=file]{position:absolute;opacity:0;width:1px;height:1px}input:focus-visible+.b{outline:3px solid Highlight}"
    "textarea,#ti{width:100%;box-sizing:border-box;font:inherit;padding:12px;border-radius:10px;margin-bottom:12px}"
    "li{margin:.5em 0;overflow-wrap:anywhere}small{opacity:.75}</style>"
    "<h1>Send to the reader</h1><h2>Books</h2><p>EPUB or plain text (.txt), without copy protection.</p>"
    "<input type=file id=f multiple accept='.epub,.txt,application/epub+zip,text/plain'><label class=b for=f>Choose books</label>"
    "<ul id=l aria-live=polite></ul><h2>Sleep pictures</h2><p>Shown while the reader sleeps. Tall pictures fill the screen.</p>"
    "<input type=file id=p multiple accept='image/*'><label class=b for=p>Choose pictures</label><ul id=k aria-live=polite></ul>"
    "<h2>Flashcards</h2><p>An Anki deck (.apkg), such as the free ones at ankiweb.net/shared/decks, or a text file. Words only: no sound or pictures. A deck sent again keeps your progress.</p>"
    "<input type=file id=d multiple><label class=b for=d>Choose decks</label><ul id=c aria-live=polite></ul><h2>Article</h2><p>Paste a web article, or any text, to read it as a book. It goes in the Articles folder.</p>"
    "<input id=ti placeholder=Title aria-label=Title maxlength=80><textarea id=a rows=5 aria-label='Text of the article'></textarea>"
    "<button id=s>Send as a book</button><h2>Note</h2><label for=t><small>Up to 4000 characters. It appears under Notes.</small></label>"
    "<textarea id=t rows=5></textarea><button id=n>Send note</button><p id=m aria-live=polite></p>"
    "<p><small>When you're done, press POWER on the reader.</small></p><script>"
    "const B=location.pathname.replace(/\\/+$/,''),$=i=>document.getElementById(i),q=[];let busy=0;"
    "function nm(s){let d=s.lastIndexOf('.'),a=[...(d<0?s:s.slice(0,d))],e=d<0?'':s.slice(d);"
    "while(encodeURIComponent(a.join('')).length>350)a.pop();return encodeURIComponent(a.join('')+e)}"
    "function put(f,s){return new Promise(r=>{const x=new XMLHttpRequest();x.open('POST',B+'/book?'+(f.art||'')+'name='+nm(f.name));"
    "x.upload.onprogress=e=>s('sending, '+Math.round(e.loaded*100/(e.total||1))+'%');"
    "x.onload=()=>r(x.status==200?'on the reader':x.responseText||'failed');x.onerror=()=>r('failed: is the reader still waiting?');x.send(f)})}"
    "async function run(){if(busy)return;busy=1;while(q.length){const[f,s]=q.shift();s('checking');let r;"
    "try{r=await(await fetch(B+'/check?'+(f.art||'')+'size='+f.size+'&name='+nm(f.name))).text()}catch(e){r='failed: is the reader still waiting?'}"
    "r=r=='ok'?await put(f,s):r;s(r);if(f.done)f.done(r=='on the reader')}busy=0}"
    "function add(f,l){const i=document.createElement('li');$(l||'l').append(i);const s=t=>{i.textContent=f.name+': '+t};s('waiting');q.push([f,s])}"
    "$('f').onchange=()=>{for(const f of $('f').files)add(f);$('f').value='';run()};"
    "async function pic(f){const u=URL.createObjectURL(f),m=new Image();try{m.src=u;await m.decode();const W=684,H=1216,w=m.naturalWidth,h=m.naturalHeight,"
    "a=Math.min(W/w,H/h),z=Math.max(W/w,H/h),s=z<=a*1.5?z:a,c=document.createElement('canvas');c.width=W;c.height=H;const g=c.getContext('2d');"
    "g.fillStyle='#fff';g.fillRect(0,0,W,H);g.imageSmoothingQuality='high';g.drawImage(m,(W-w*s)/2,(H-h*s)/2,w*s,h*s);"
    "const b=await new Promise(r=>c.toBlob(r,'image/jpeg',.9)),o=new File([b],f.name.replace(/\\.[^.]*$/,'')+'.jpg');o.art='pic=1&';return o}"
    "finally{URL.revokeObjectURL(u)}}"
    "$('p').onchange=async()=>{const v=[...$('p').files];$('p').value='';for(const f of v){try{add(await pic(f),'k')}"
    "catch(e){const i=document.createElement('li');i.textContent=f.name+': this browser cannot open it';$('k').append(i)}}run()};"
    "let J;const js=()=>J||(J=new Promise((r,x)=>{const s=document.createElement('script');s.src=B+'/anki.js';s.onload=r;s.onerror=()=>{J=0;x(new Error('failed: is the reader still waiting?'))};document.head.append(s)}));"
    "$('d').onchange=async()=>{const v=[...$('d').files];$('d').value='';for(const f of v){"
    "let b=f;if(/\\.(apkg|colpkg|zip)$/i.test(f.name)){const i=document.createElement('li'),s=t=>{i.textContent=f.name+': '+t};$('c').append(i);s('opening the deck');"
    "try{await js();const d=await ankiDeck(f),k=(n,t)=>n?' '+n+(n==1?' has ':' have ')+t+' the reader cannot show.':'';b=d.text;s(d.cards+(d.cards==1?' card.':' cards.')+k(d.pictures,'pictures')+k(d.letters,'letters'))}"
    "catch(e){s(e.message);continue}}"
    "const o=new File([b],f.name.replace(/\\.[^.]*$/,'')+'.txt');o.art='deck=1&';add(o,'c')}run()};"
    "$('s').onclick=()=>{const t=$('a').value.trim();if(!t)return;let h=$('ti').value.trim();const d=h?h+'\\n\\n'+t:t;"
    "if(!h)h=t.split('\\n')[0].slice(0,60).trim();const f=new File([d],h+'.txt',{type:'text/plain'});f.art='art=1&';"
    "f.done=ok=>{if(ok&&$('a').value.trim()==t)$('a').value=$('ti').value=''};add(f);run()};"
    "$('n').onclick=async()=>{const t=$('t').value;if(!t.trim())return;$('n').disabled=1;$('m').textContent='Sending...';"
    "try{const r=await fetch(B+'/note',{method:'POST',body:t}),x=await r.text();$('m').textContent=r.ok?'The note is on the reader.':x;"
    "if(r.ok)$('t').value=''}catch(e){$('m').textContent='Failed: is the reader still waiting?'}$('n').disabled=0};"
    "</script></html>";

static esp_err_t ph_say(httpd_req_t *r, const char *status, const char *text)
{
    httpd_resp_set_status(r, status);
    httpd_resp_set_type(r, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(r, "Cache-Control", "no-store");
    return httpd_resp_sendstr(r, text);
}
/* the part of the address after the number, or NULL (and an answer sent) if the number is wrong */
static const char *ph_path(httpd_req_t *r)
{
    s_ph->last = esp_timer_get_time();
    const size_t n = strlen(s_ph->code);
    const char *u = r->uri;
    if (s_ph->wrong < 50 && u[0] == '/' && !strncmp(u + 1, s_ph->code, n) && (u[n + 1] == 0 || u[n + 1] == '/' || u[n + 1] == '?')) return u + n + 1;
    if (strcmp(u, "/") && strcmp(u, "/favicon.ico")) s_ph->wrong++;        /* 50 guesses at most */
    ph_say(r, "404 Not Found", "Type the whole address shown on the reader, with the number at the end.");
    return NULL;
}
/* where a book sent as ?name= goes; an error for the phone, or NULL */
static const char *ph_target(httpd_req_t *r, const char *path, int64_t size, char *name, char *full, size_t fulln)
{
    const char *q = strstr(path, "name=");
    char raw[512];
    uint64_t total = 0, freeb = 0;
    struct stat st;
    strlcpy(raw, q ? q + 5 : "", sizeof(raw));
    raw[strcspn(raw, "&")] = 0;
    ph_unescape(raw);
    char file[96];
    const bool pic = strstr(path, "pic=1&") != NULL;       /* a picture for the sleep screen, made to fit by the page */
    if (!ph_file_name(raw, file, sizeof(file) - 4, pic)) return pic ? "not a picture" : "not a book the reader can open (EPUB or .txt)";
    if (size <= 0) return "the file is empty";
    if (esp_vfs_fat_info(SD_MOUNT, &total, &freeb) != ESP_OK || (uint64_t)size + (4 << 20) > freeb) return "not enough room on the SD card";
    if (pic) {                                             /* phones call many pictures the same: number them */
        mkdir(SP_DIR, 0775);
        strlcpy(name, file, BOOK_NAME_MAX);
        for (int k = 2; snprintf(full, fulln, "%s/%s", SP_DIR, name), stat(full, &st) == 0; k++) {
            if (k > 999) return "too many pictures with this name";
            snprintf(name, BOOK_NAME_MAX, "%.*s %d.jpg", (int)strlen(file) - 4, file, k);
        }
        return NULL;
    }
    if (strstr(path, "deck=1&")) {                         /* a deck may be sent again: its progress is kept apart */
        if (!strcasecmp(file, CD_WORDS)) return "the reader keeps its own deck with this name: rename the file";
        mkdir(CD_DIR, 0775);
        strlcpy(name, file, BOOK_NAME_MAX);
        snprintf(full, fulln, "%s/%s", CD_DIR, name);
        return NULL;
    }
    const bool art = strstr(path, "art=1") != NULL;        /* pasted text gets its own folder */
    if (art) mkdir(BOOKS_DIR "/Articles", 0775);
    snprintf(name, BOOK_NAME_MAX, "%s%s", art ? "Articles/" : "", file);
    snprintf(full, fulln, "%s/%s", BOOKS_DIR, name);
    if (stat(full, &st) == 0) return "already on the reader";
    return NULL;
}
static esp_err_t ph_get(httpd_req_t *r)
{
    const char *p = ph_path(r);
    if (!p) return ESP_OK;
    if (!strncmp(p, "/check", 6)) {
        char name[BOOK_NAME_MAX], full[300];
        const char *z = strstr(p, "size="), *why = ph_target(r, p, z ? atoll(z + 5) : 0, name, full, sizeof(full));
        return ph_say(r, "200 OK", why ? why : "ok");
    }
    if (!strcmp(p, "/anki.js")) {                          /* opens .apkg files, on the phone */
        extern const char anki_js[] asm("_binary_anki_js_start");
        httpd_resp_set_type(r, "text/javascript; charset=utf-8");
        httpd_resp_set_hdr(r, "Cache-Control", "no-store");
        return httpd_resp_send(r, anki_js, HTTPD_RESP_USE_STRLEN);
    }
    if (*p && strcmp(p, "/")) return ph_say(r, "404 Not Found", "Nothing here.");
    httpd_resp_set_type(r, "text/html; charset=utf-8");
    httpd_resp_set_hdr(r, "Cache-Control", "no-store");
    return httpd_resp_send(r, s_ph_page, sizeof(s_ph_page) - 1);
}
/* the next piece of what is being sent; 0 or less when it stops short */
static int ph_recv(httpd_req_t *r, char *b, size_t n)
{
    for (int k = 0; k < 3 && !s_ph->stop; k++) {
        const int got = httpd_req_recv(r, b, n);
        if (got != HTTPD_SOCK_ERR_TIMEOUT) { s_ph->last = esp_timer_get_time(); return got; }
    }
    return 0;
}
static esp_err_t ph_post(httpd_req_t *r)
{
    const char *p = ph_path(r);
    if (!p) return ESP_FAIL;                               /* closes the connection: the rest of the file isn't read */
    const size_t len = r->content_len;
    if (!strncmp(p, "/note", 5)) {
        if (len == 0 || len > NT_MAX) { ph_say(r, "413 Too Large", "The note is too long: 4000 characters at most, fewer with accents."); return ESP_FAIL; }
        char *b = malloc(len + 1), path[340];
        size_t n = 0, o = 0;
        while (b && n < len) { const int g = ph_recv(r, b + n, len - n); if (g <= 0) break; n += g; }
        bool ok = b && n == len;
        if (ok) {
            for (size_t i = 0; i < n; i++) if (b[i] != '\r') b[o++] = b[i];
            note_new_path(path, sizeof(path));
            ok = note_write(path, b, o);
        }
        free(b);
        if (!ok) { ph_say(r, "500 Failed", "Couldn't save the note."); return ESP_FAIL; }
        s_ph->notes++;
        return ph_say(r, "200 OK", "ok");
    }
    if (strncmp(p, "/book", 5)) { ph_say(r, "404 Not Found", "Nothing here."); return ESP_FAIL; }
    char name[BOOK_NAME_MAX], full[300];
    const char *why = ph_target(r, p, (int64_t)len, name, full, sizeof(full));
    if (why) { ph_say(r, "409 Conflict", why); return ESP_FAIL; }
    const bool pic = strstr(p, "pic=1&") != NULL, deck = strstr(p, "deck=1&") != NULL;
    #define PH_TMP BOOKS_DIR "/phone.part"
    /* big pieces straight to the card: FILE buffering would cut them up */
    size_t bn = 16384, have = 0;
    char *b = heap_caps_malloc(bn, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    if (!b) b = heap_caps_malloc(bn = 4096, MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    const int f = b ? open(PH_TMP, O_WRONLY | O_CREAT | O_TRUNC, 0664) : -1;
    int64_t card = 0;
    size_t n = 0;
    const int64_t t0 = esp_timer_get_time();
    if (f < 0) why = "the reader couldn't write to its SD card";
    while (!why && n < len) {
        const size_t want = len - n < bn - have ? len - n : bn - have;
        const int g = ph_recv(r, b + have, want);
        if (g <= 0) { why = "interrupted: try again"; break; }
        n += g; have += g;
        if (n == (size_t)g && is_epub(name) && (g < 2 || b[0] != 'P' || b[1] != 'K')) { why = "this isn't really an EPUB"; break; }
        if (n == (size_t)g && pic && (g < 2 || (uint8_t)b[0] != 0xFF || (uint8_t)b[1] != 0xD8)) { why = "this isn't really a picture"; break; }
        if (deck && memchr(b + have - g, 0, (size_t)g)) { why = "this isn't a text file"; break; }
        if (have < bn && n < len) continue;
        const int64_t c0 = esp_timer_get_time();
        if (write(f, b, have) != (ssize_t)have) { why = "the reader couldn't write to its SD card"; break; }
        card += esp_timer_get_time() - c0;
        have = 0;
    }
    if (f >= 0 && close(f) != 0 && !why) why = "the reader couldn't write to its SD card";
    free(b);
    if (!why && deck) unlink(full);
    if (!why && rename(PH_TMP, full) != 0) why = "the reader couldn't save it";
    const long ms = (long)((esp_timer_get_time() - t0) / 1000);
    ESP_LOGI(TAG, "from phone: %u of %u bytes in %ld ms, %ld of them on the card: %s", (unsigned)n, (unsigned)len, ms, (long)(card / 1000), why ? why : "ok");
    sdlog("from phone: %u of %u bytes in %ld ms, %ld of them on the card: %s", (unsigned)n, (unsigned)len, ms, (long)(card / 1000), why ? why : "ok");
    if (why) { unlink(PH_TMP); ph_say(r, "500 Failed", why); return ESP_FAIL; }
    if (pic) { s_ph->pics++; return ph_say(r, "200 OK", "ok"); }
    if (deck) { s_ph->decks++; return ph_say(r, "200 OK", "ok"); }
    if (s_ph->books < PH_NAMES) strlcpy(s_ph->names[s_ph->books], name, BOOK_NAME_MAX);
    s_ph->books++;
    return ph_say(r, "200 OK", "ok");
}
/* runs with Wi-Fi on and no framebuffer, until POWER or HOME, or nothing has happened for a while */
static const char *ph_serve(void)
{
    httpd_handle_t h = NULL;
    httpd_config_t c = HTTPD_DEFAULT_CONFIG();
    c.stack_size = 7168; c.max_open_sockets = 4; c.lru_purge_enable = true; c.recv_wait_timeout = 8; c.send_wait_timeout = 8;
    c.uri_match_fn = httpd_uri_match_wildcard;
    if (httpd_start(&h, &c) != ESP_OK) return "The page couldn't start";
    const httpd_uri_t g = { .uri = "/*", .method = HTTP_GET, .handler = ph_get }, p = { .uri = "/*", .method = HTTP_POST, .handler = ph_post };
    httpd_register_uri_handler(h, &g);
    httpd_register_uri_handler(h, &p);
    ESP_LOGI(TAG, "phone page: up, heap free %u, largest block %u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    s_ph->last = esp_timer_get_time();
    while (esp_timer_get_time() - s_ph->last < PH_IDLE_S * 1000000LL) {
        if (btn_poll() == BTN_SELECT || touch_poll().type == EV_HOME) break;
        vTaskDelay(pdMS_TO_TICKS(15));
    }
    s_ph->stop = true;                                     /* a file still coming in is given up */
    httpd_stop(h);
    return NULL;
}
static void ph_draw(const char *url)
{
    uint8_t (*m)[QR_N] = malloc(QR_N * QR_N);
    draw_header("From your phone");
    font_text_c(&font_body, SCR_W / 2, 160, "On the same Wi-Fi as the reader,", 3);
    font_text_c(&font_body, SCR_W / 2, 206, "scan this with your phone's camera:", 3);
    if (m && qr_make(url, m)) {
        const int px = 18, x0 = (SCR_W - QR_N * px) / 2, y0 = 290;
        for (int r = 0; r < QR_N; r++) for (int c = 0; c < QR_N; c++) if (m[r][c]) fb_rect(x0 + c * px, y0 + r * px, px, px, L_BLACK);
    }
    free(m);
    font_text_c(&font_body, SCR_W / 2, 860, "or type this address:", 3);
    font_text_c(&font_title, SCR_W / 2, 925, url, 3);
    font_text_c(&font_small, SCR_W / 2, 1010, "The page answers a few seconds after this appears.", 2);
    font_text_c(&font_small, SCR_W / 2, 1046, "This screen doesn't change while books arrive.", 2);
    draw_footer("POWER or HOME: finish");
}
static void app_phone(void)
{
    if (sd_mount() != ESP_OK || !(s_ph = calloc(1, sizeof(*s_ph)))) { draw_message("From your phone", "Needs the SD card", NULL); show_full(); vTaskDelay(pdMS_TO_TICKS(2000)); return; }
    mkdir(BOOKS_DIR, 0775);
    snprintf(s_ph->code, sizeof(s_ph->code), "%04u", (unsigned)(1000 + esp_random() % 9000));
    draw_message("From your phone", "Connecting to Wi-Fi...", NULL);
    show_full();
    uint32_t shown = 0;
    const char *why = NULL;
    bool served = false;
    for (int k = 0; k < 4 && !served && !why && s_fatal == ESP_OK; k++) {
        esp_netif_ip_info_t ip = { 0 };
        hw_wdt_stop();
        fb_give();
        if (wifi_on(&why) == ESP_OK) {
            why = NULL;
            esp_netif_get_ip_info(s_sta, &ip);
            if (ip.ip.addr && ip.ip.addr == shown) { why = ph_serve(); served = true; }
            else if (!ip.ip.addr) why = "The Wi-Fi gave no address";
        }
        wifi_off();
        if (s_fatal == ESP_OK) s_fatal = fb_take();
        hw_wdt_start(4000);
        if (s_fatal != ESP_OK) break;
        if (!served && !why) {
            char url[48];
            shown = ip.ip.addr;
            snprintf(url, sizeof(url), "http://" IPSTR "/%s", IP2STR(&ip.ip), s_ph->code);
            ph_draw(url);
            show_full();
        }
    }
    s_last_input_us = esp_timer_get_time();
    if (s_fatal == ESP_OK) {
        if (!served && !why) why = "The Wi-Fi keeps changing the address";
        char s[64];
        if (s_ph->pics && cfg_int("sleep_screen", 1) != 3) {   /* sending one is choosing them */
            cfg_set("sleep_screen", "3");
            s_sleep_screen_on = true;
            if (cfg_save() != ESP_OK) ESP_LOGE(TAG, "phone page: the settings couldn't be saved");
        }
        draw_header("From your phone");
        int y = 200;
        if (why) font_text_c(&font_body, SCR_W / 2, 440, why, 3);
        else {
            if (s_ph->books) snprintf(s, sizeof(s), s_ph->books == 1 ? "%d book arrived:" : "%d books arrived:", s_ph->books);
            else strlcpy(s, s_ph->notes || s_ph->pics || s_ph->decks ? "" : "Nothing was sent.", sizeof(s));
            font_text_c(&font_title, SCR_W / 2, y, s, 3); y += 80;
            for (int i = 0; i < s_ph->books && i < PH_NAMES; i++, y += 52) font_text(&font_body, 44, y, s_ph->names[i], 3, SCR_W - 88);
            if (s_ph->books > PH_NAMES) { snprintf(s, sizeof(s), "and %d more", s_ph->books - PH_NAMES); font_text(&font_body, 44, y, s, 2, 0); y += 52; }
            y += 30;
            if (s_ph->notes) { snprintf(s, sizeof(s), s_ph->notes == 1 ? "%d note, under Notes" : "%d notes, under Notes", s_ph->notes); font_text_c(&font_body, SCR_W / 2, y, s, 3); y += 60; }
            if (s_ph->decks) { snprintf(s, sizeof(s), s_ph->decks == 1 ? "%d deck, under Flashcards" : "%d decks, under Flashcards", s_ph->decks); font_text_c(&font_body, SCR_W / 2, y, s, 3); y += 60; }
            if (s_ph->pics) {
                snprintf(s, sizeof(s), s_ph->pics == 1 ? "%d picture, shown while asleep" : "%d pictures, shown while asleep", s_ph->pics);
                font_text_c(&font_body, SCR_W / 2, y, s, 3);
            }
        }
        draw_footer("Any button: back");
        show_full();
        wait_event(-1);
    }
    free(s_ph); s_ph = NULL;
}
