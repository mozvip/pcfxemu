/* libretro core for pcfxemu.
 *
 * Thin frontend that maps the libretro API onto the existing headless C API
 * (pcfx_headless_*) exposed by headless/pcfx_headless.h.  All of the emulation
 * lives in the shared shell/emu core; this file only translates input, video,
 * audio, save states, memory regions and disc swapping between the two APIs.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>

#include "libretro.h"
#include "pcfx_headless.h"

/* PC-FX video is rendered into a 512x240 framebuffer (256 or 512 active). */
#define PCFX_MAX_WIDTH  512
#define PCFX_MAX_HEIGHT 240
#define PCFX_FPS        (60000.0 / 1001.0) /* 59.94 Hz, matches the Y4M timing */
#define PCFX_SAMPLE_RATE 44100             /* SOUND_OUTPUT_FREQUENCY on desktop */

#define MAX_DISCS 16

/* ---- in-memory state helpers provided by shell/emu/core.c ---- */
size_t PCFX_StateSerializeSize(void);
bool   PCFX_StateSerialize(void *data, size_t size);
bool   PCFX_StateUnserialize(const void *data, size_t size);

/* ---- memory regions exposed by shell/emu/core.c (not in the public header) ---- */
uint8_t *PCFX_Headless_CoreRAM(size_t *size);
uint8_t *PCFX_Headless_CoreSaveRAM(size_t *size);

/* ---- libretro callbacks ---- */
static retro_environment_t        environ_cb;
static retro_video_refresh_t      video_cb;
static retro_audio_sample_t       audio_cb;
static retro_audio_sample_batch_t audio_batch_cb;
static retro_input_poll_t         input_poll_cb;
static retro_input_state_t        input_state_cb;
static retro_log_printf_t         log_cb;

/* ---- core state ---- */
static PCFX_Headless *emu;
static bool          content_loaded;

static char base_dir[2048];
static char save_dir[2048];

/* Multi-disc (m3u) support. */
static char     disc_paths[MAX_DISCS][2048];
static unsigned disc_count;
static unsigned disc_index;
static bool     disc_ejected;

/* Per-player PC-FX pad bitfields, rebuilt every frame from the RetroPad. */
static uint16_t pad_state[2];

static void fallback_log(enum retro_log_level level, const char *fmt, ...)
{
   va_list ap;
   (void)level;
   va_start(ap, fmt);
   vfprintf(stderr, fmt, ap);
   va_end(ap);
}

/* ------------------------------------------------------------------ */
/* Audio: the headless callback fires synchronously inside run_frame,  */
/* which itself runs inside retro_run, so we can forward batches live. */
/* ------------------------------------------------------------------ */
static void audio_callback(void *userdata, const int16_t *samples, uint32_t frames)
{
   (void)userdata;
   if (!samples || !frames)
      return;
   if (audio_batch_cb)
   {
      /* libretro batch expects interleaved L/R int16, frame == stereo pair. */
      uint32_t done = 0;
      while (done < frames)
         done += (uint32_t)audio_batch_cb(samples + done * 2, frames - done);
   }
   else if (audio_cb)
   {
      for (uint32_t i = 0; i < frames; i++)
         audio_cb(samples[i * 2], samples[i * 2 + 1]);
   }
}

/* ------------------------------------------------------------------ */
/* Core options                                                        */
/* ------------------------------------------------------------------ */
static const struct retro_variable core_options[] =
{
   { "pcfx_emulated_system",   "System (restart); Auto|PC-FX|PC-FXGA" },
   { "pcfx_3d_hardware",       "HuC6273 3D hardware (restart); enabled|disabled" },
   { "pcfx_fast_video",        "Fast video backend (restart); disabled|enabled" },
   { "pcfx_cd_speed",          "CD-ROM speed; 2x|1x|4x|8x|16x" },
   { "pcfx_bios_english_patch","Patch BIOS to English; disabled|enabled" },
   { NULL, NULL }
};

static const char *option_value(const char *key)
{
   struct retro_variable var = { key, NULL };
   if (environ_cb && environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE, &var) && var.value)
      return var.value;
   return NULL;
}

static int parse_cd_speed(const char *v)
{
   if (!v) return 2;
   if (!strcmp(v, "1x"))  return 1;
   if (!strcmp(v, "4x"))  return 4;
   if (!strcmp(v, "8x"))  return 8;
   if (!strcmp(v, "16x")) return 16;
   return 2;
}

/* Apply options that can change at runtime. */
static void apply_live_options(void)
{
   const char *v;

   if (!emu)
      return;

   v = option_value("pcfx_cd_speed");
   pcfx_headless_set_cd_speed(emu, (uint32_t)parse_cd_speed(v));

   v = option_value("pcfx_bios_english_patch");
   {
      uint32_t flags = pcfx_headless_get_bios_patches(emu);
      if (v && !strcmp(v, "enabled"))
         flags |= PCFX_BIOS_PATCH_ENGLISH;
      else
         flags &= ~(uint32_t)PCFX_BIOS_PATCH_ENGLISH;
      pcfx_headless_set_bios_patches(emu, flags);
   }
}

/* Build the create-time config from options that require a restart. */
static void build_config(PCFX_HeadlessConfig *cfg)
{
   const char *v;

   memset(cfg, 0, sizeof(*cfg));
   cfg->bios_dir   = base_dir[0] ? base_dir : ".";
   cfg->save_dir   = save_dir[0] ? save_dir : cfg->bios_dir;
   cfg->sound_rate = PCFX_SAMPLE_RATE;

   v = option_value("pcfx_emulated_system");
   if (v && !strcmp(v, "PC-FX"))       cfg->prefer_fxga_bios = 0;
   else if (v && !strcmp(v, "PC-FXGA")) cfg->prefer_fxga_bios = 1;
   else                                 cfg->prefer_fxga_bios = 2; /* Auto */

   v = option_value("pcfx_3d_hardware");
   cfg->disable_3d_hardware = (v && !strcmp(v, "disabled")) ? 1 : 0;

   v = option_value("pcfx_fast_video");
   cfg->fast_video = (v && !strcmp(v, "enabled")) ? 1 : 0;

   cfg->cd_speed = parse_cd_speed(option_value("pcfx_cd_speed"));

   v = option_value("pcfx_bios_english_patch");
   if (v && !strcmp(v, "enabled"))
      cfg->bios_patch_flags |= PCFX_BIOS_PATCH_ENGLISH;

   cfg->adpcm_suppress_reset_clicks = 1;
}

/* ------------------------------------------------------------------ */
/* Disc control (m3u)                                                  */
/* ------------------------------------------------------------------ */
static void path_dirname(const char *path, char *out, size_t out_size)
{
   const char *slash = strrchr(path, '/');
#ifdef _WIN32
   const char *bslash = strrchr(path, '\\');
   if (!slash || (bslash && bslash > slash)) slash = bslash;
#endif
   if (!slash)
   {
      snprintf(out, out_size, ".");
      return;
   }
   size_t n = (size_t)(slash - path);
   if (n >= out_size) n = out_size - 1;
   memcpy(out, path, n);
   out[n] = '\0';
}

static bool has_extension(const char *path, const char *ext)
{
   const char *dot = strrchr(path, '.');
   return dot && !strcasecmp(dot, ext);
}

/* Parse an .m3u playlist into disc_paths[]; returns false if not an m3u. */
static bool load_m3u(const char *path)
{
   if (!has_extension(path, ".m3u"))
      return false;

   FILE *fp = fopen(path, "r");
   if (!fp)
      return false;

   char dir[2048];
   path_dirname(path, dir, sizeof(dir));

   disc_count = 0;
   char line[2048];
   while (disc_count < MAX_DISCS && fgets(line, sizeof(line), fp))
   {
      /* Trim trailing newline / whitespace. */
      size_t len = strlen(line);
      while (len && (line[len - 1] == '\n' || line[len - 1] == '\r' ||
                     line[len - 1] == ' '  || line[len - 1] == '\t'))
         line[--len] = '\0';
      /* Skip blanks and comments/extensions. */
      if (!len || line[0] == '#')
         continue;

      if (line[0] == '/' ||
#ifdef _WIN32
          (len > 1 && line[1] == ':') ||
#endif
          0)
         snprintf(disc_paths[disc_count], sizeof(disc_paths[0]), "%s", line);
      else
         snprintf(disc_paths[disc_count], sizeof(disc_paths[0]), "%s/%s", dir, line);
      disc_count++;
   }
   fclose(fp);
   return disc_count > 0;
}

static bool dc_set_eject_state(bool ejected)
{
   if (!emu)
      return false;
   /* On (re-)insertion, swap to the currently selected disc. */
   if (disc_ejected && !ejected && disc_count > 0)
   {
      if (!pcfx_headless_swap_disc(emu, disc_paths[disc_index]))
      {
         log_cb(RETRO_LOG_ERROR, "[PCFX] disc swap failed: %s\n",
                pcfx_headless_last_error(emu));
         return false;
      }
   }
   disc_ejected = ejected;
   return true;
}

static bool     dc_get_eject_state(void)       { return disc_ejected; }
static unsigned dc_get_image_index(void)       { return disc_index; }
static unsigned dc_get_num_images(void)        { return disc_count ? disc_count : 1; }

static bool dc_set_image_index(unsigned index)
{
   if (index >= disc_count)
      return false;
   disc_index = index;
   return true;
}

static bool dc_replace_image_index(unsigned index, const struct retro_game_info *info)
{
   if (index >= MAX_DISCS)
      return false;
   if (!info || !info->path)
   {
      /* Remove the entry. */
      if (index < disc_count)
      {
         for (unsigned i = index; i + 1 < disc_count; i++)
            memcpy(disc_paths[i], disc_paths[i + 1], sizeof(disc_paths[0]));
         disc_count--;
      }
      return true;
   }
   snprintf(disc_paths[index], sizeof(disc_paths[0]), "%s", info->path);
   if (index >= disc_count)
      disc_count = index + 1;
   return true;
}

static bool dc_add_image_index(void)
{
   if (disc_count >= MAX_DISCS)
      return false;
   disc_paths[disc_count][0] = '\0';
   disc_count++;
   return true;
}

static void setup_disk_control(void)
{
   struct retro_disk_control_callback dcb;
   memset(&dcb, 0, sizeof(dcb));
   dcb.set_eject_state     = dc_set_eject_state;
   dcb.get_eject_state     = dc_get_eject_state;
   dcb.get_image_index     = dc_get_image_index;
   dcb.set_image_index     = dc_set_image_index;
   dcb.get_num_images      = dc_get_num_images;
   dcb.replace_image_index = dc_replace_image_index;
   dcb.add_image_index     = dc_add_image_index;
   if (environ_cb)
      environ_cb(RETRO_ENVIRONMENT_SET_DISK_CONTROL_INTERFACE, &dcb);
}

/* ------------------------------------------------------------------ */
/* libretro entry points                                               */
/* ------------------------------------------------------------------ */
void retro_set_environment(retro_environment_t cb)
{
   environ_cb = cb;

   /* The PC-FX BIOS boots standalone (CD player / settings), so allow
    * starting the core with no content. */
   bool no_rom = true;
   cb(RETRO_ENVIRONMENT_SET_SUPPORT_NO_GAME, &no_rom);
   cb(RETRO_ENVIRONMENT_SET_VARIABLES, (void *)core_options);
}

void retro_set_video_refresh(retro_video_refresh_t cb)      { video_cb = cb; }
void retro_set_audio_sample(retro_audio_sample_t cb)        { audio_cb = cb; }
void retro_set_audio_sample_batch(retro_audio_sample_batch_t cb) { audio_batch_cb = cb; }
void retro_set_input_poll(retro_input_poll_t cb)            { input_poll_cb = cb; }
void retro_set_input_state(retro_input_state_t cb)          { input_state_cb = cb; }

unsigned retro_api_version(void) { return RETRO_API_VERSION; }

void retro_init(void)
{
   struct retro_log_callback logging;
   if (environ_cb && environ_cb(RETRO_ENVIRONMENT_GET_LOG_INTERFACE, &logging) && logging.log)
      log_cb = logging.log;
   else
      log_cb = fallback_log;

   const char *dir = NULL;
   if (environ_cb && environ_cb(RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY, &dir) && dir)
      snprintf(base_dir, sizeof(base_dir), "%s", dir);
   else
      snprintf(base_dir, sizeof(base_dir), ".");

   dir = NULL;
   if (environ_cb && environ_cb(RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY, &dir) && dir)
      snprintf(save_dir, sizeof(save_dir), "%s", dir);
   else
      snprintf(save_dir, sizeof(save_dir), "%s", base_dir);
}

void retro_deinit(void)
{
   if (emu)
   {
      pcfx_headless_destroy(emu);
      emu = NULL;
   }
   content_loaded = false;
}

void retro_get_system_info(struct retro_system_info *info)
{
   memset(info, 0, sizeof(*info));
   info->library_name     = "PCFXEmu";
#ifndef GIT_VERSION
#define GIT_VERSION ""
#endif
   info->library_version  = "v1.23" GIT_VERSION;
   info->valid_extensions = "cue|ccd|toc|chd|m3u|fx|ex|exe";
   info->need_fullpath    = true;  /* We load straight from the file path. */
   info->block_extract    = true;
}

void retro_get_system_av_info(struct retro_system_av_info *info)
{
   memset(info, 0, sizeof(*info));
   info->geometry.base_width   = 256;
   info->geometry.base_height  = PCFX_MAX_HEIGHT;
   info->geometry.max_width    = PCFX_MAX_WIDTH;
   info->geometry.max_height   = PCFX_MAX_HEIGHT;
   info->geometry.aspect_ratio = 4.0f / 3.0f;
   info->timing.fps            = PCFX_FPS;
   info->timing.sample_rate    = (double)PCFX_SAMPLE_RATE;
}

void retro_set_controller_port_device(unsigned port, unsigned device)
{
   if (!emu || port > 1)
      return;
   /* Port 1 may be switched to the PC-FX mouse; pads otherwise. */
   if (port == 0)
      pcfx_headless_set_controller_type(emu, device == RETRO_DEVICE_MOUSE ? 1 : 0);
}

bool retro_load_game(const struct retro_game_info *game)
{
   enum retro_pixel_format fmt = RETRO_PIXEL_FORMAT_RGB565;
   if (!environ_cb(RETRO_ENVIRONMENT_SET_PIXEL_FORMAT, &fmt))
   {
      log_cb(RETRO_LOG_ERROR, "[PCFX] RGB565 pixel format not supported\n");
      return false;
   }

   if (emu)
   {
      pcfx_headless_destroy(emu);
      emu = NULL;
   }

   PCFX_HeadlessConfig cfg;
   build_config(&cfg);
   emu = pcfx_headless_create(&cfg);
   if (!emu)
   {
      log_cb(RETRO_LOG_ERROR, "[PCFX] failed to create emulator instance\n");
      return false;
   }
   pcfx_headless_set_audio_callback(emu, audio_callback, NULL);

   /* Resolve the disc list (single file or m3u playlist). */
   disc_count   = 0;
   disc_index   = 0;
   disc_ejected = false;

   const char *load_path = game ? game->path : NULL;
   if (load_path && load_m3u(load_path))
      load_path = disc_paths[0];
   else if (load_path)
   {
      snprintf(disc_paths[0], sizeof(disc_paths[0]), "%s", load_path);
      disc_count = 1;
   }

   if (!pcfx_headless_load_cd(emu, load_path))
   {
      log_cb(RETRO_LOG_ERROR, "[PCFX] failed to load content: %s\n",
             pcfx_headless_last_error(emu));
      pcfx_headless_destroy(emu);
      emu = NULL;
      return false;
   }

   setup_disk_control();
   content_loaded = true;
   return true;
}

bool retro_load_game_special(unsigned type, const struct retro_game_info *info, size_t num)
{
   (void)type; (void)info; (void)num;
   return false;
}

void retro_unload_game(void)
{
   if (emu)
   {
      pcfx_headless_destroy(emu);
      emu = NULL;
   }
   content_loaded = false;
   disc_count = 0;
}

/* RetroPad -> PC-FX pad.  Mirrors the SDL3 frontend's physical layout:
 * I/II/III/IV map to the four face buttons, V/VI to the shoulders. */
static uint16_t read_retropad(unsigned port)
{
   uint16_t state = 0;
   if (!input_state_cb)
      return 0;

#define BTN(id) input_state_cb(port, RETRO_DEVICE_JOYPAD, 0, (id))
   if (BTN(RETRO_DEVICE_ID_JOYPAD_UP))     state |= PCFX_PAD_UP;
   if (BTN(RETRO_DEVICE_ID_JOYPAD_DOWN))   state |= PCFX_PAD_DOWN;
   if (BTN(RETRO_DEVICE_ID_JOYPAD_LEFT))   state |= PCFX_PAD_LEFT;
   if (BTN(RETRO_DEVICE_ID_JOYPAD_RIGHT))  state |= PCFX_PAD_RIGHT;
   if (BTN(RETRO_DEVICE_ID_JOYPAD_B))      state |= PCFX_PAD_A; /* I   */
   if (BTN(RETRO_DEVICE_ID_JOYPAD_A))      state |= PCFX_PAD_B; /* II  */
   if (BTN(RETRO_DEVICE_ID_JOYPAD_Y))      state |= PCFX_PAD_C; /* III */
   if (BTN(RETRO_DEVICE_ID_JOYPAD_X))      state |= PCFX_PAD_X; /* IV  */
   if (BTN(RETRO_DEVICE_ID_JOYPAD_L))      state |= PCFX_PAD_Y; /* V   */
   if (BTN(RETRO_DEVICE_ID_JOYPAD_R))      state |= PCFX_PAD_Z; /* VI  */
   if (BTN(RETRO_DEVICE_ID_JOYPAD_START))  state |= PCFX_PAD_START;
   if (BTN(RETRO_DEVICE_ID_JOYPAD_SELECT)) state |= PCFX_PAD_SELECT;
#undef BTN
   return state;
}

void retro_run(void)
{
   bool updated = false;
   if (environ_cb && environ_cb(RETRO_ENVIRONMENT_GET_VARIABLE_UPDATE, &updated) && updated)
      apply_live_options();

   if (!emu || !content_loaded)
      return;

   if (input_poll_cb)
      input_poll_cb();

   for (unsigned p = 0; p < 2; p++)
   {
      pad_state[p] = read_retropad(p);
      pcfx_headless_set_pad(emu, p, pad_state[p]);
   }

   /* Relative mouse on port 1 when in mouse mode. */
   if (pcfx_headless_get_controller_type(emu) == 1 && input_state_cb)
   {
      int32_t dx = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_X);
      int32_t dy = input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_Y);
      uint16_t mb = 0;
      if (input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_LEFT))
         mb |= PCFX_PAD_A;
      if (input_state_cb(0, RETRO_DEVICE_MOUSE, 0, RETRO_DEVICE_ID_MOUSE_RIGHT))
         mb |= PCFX_PAD_B;
      pcfx_headless_set_mouse(emu, dx, dy, mb);
   }

   /* Audio is forwarded from inside run_frame via audio_callback(). */
   pcfx_headless_run_frame(emu);

   /* Present the active display rectangle from the RGB565 framebuffer. */
   int w = 0, h = 0, pitch = 0;
   const uint16_t *pixels = pcfx_headless_get_rgb565(emu, &w, &h, &pitch);
   if (pixels && video_cb)
   {
      int rx = 0, ry = 0, rw = w, rh = h;
      pcfx_headless_get_display_rect(emu, &rx, &ry, &rw, &rh);
      if (rx < 0 || ry < 0 || rw <= 0 || rh <= 0 || rx + rw > w || ry + rh > h)
      {
         rx = 0; ry = 0; rw = w; rh = h;
      }
      const uint16_t *base = pixels + (size_t)ry * (size_t)pitch + (size_t)rx;
      video_cb(base, (unsigned)rw, (unsigned)rh, (size_t)pitch * sizeof(uint16_t));
   }
   else if (video_cb)
   {
      video_cb(NULL, 0, 0, 0);
   }
}

void retro_reset(void)
{
   if (emu)
      pcfx_headless_soft_reset(emu);
}

/* ---- save states ---- */
size_t retro_serialize_size(void)
{
   return content_loaded ? PCFX_StateSerializeSize() : 0;
}

bool retro_serialize(void *data, size_t size)
{
   return content_loaded ? PCFX_StateSerialize(data, size) : false;
}

bool retro_unserialize(const void *data, size_t size)
{
   return content_loaded ? PCFX_StateUnserialize(data, size) : false;
}

/* ---- memory regions ---- */
void *retro_get_memory_data(unsigned id)
{
   size_t size = 0;
   if (id == RETRO_MEMORY_SYSTEM_RAM)
      return PCFX_Headless_CoreRAM(&size);
   if (id == RETRO_MEMORY_SAVE_RAM)
      return PCFX_Headless_CoreSaveRAM(&size);
   return NULL;
}

size_t retro_get_memory_size(unsigned id)
{
   size_t size = 0;
   if (id == RETRO_MEMORY_SYSTEM_RAM)
   {
      PCFX_Headless_CoreRAM(&size);
      return size;
   }
   if (id == RETRO_MEMORY_SAVE_RAM)
   {
      PCFX_Headless_CoreSaveRAM(&size);
      return size;
   }
   return 0;
}

/* ---- cheats / region (unsupported) ---- */
void retro_cheat_reset(void) {}
void retro_cheat_set(unsigned index, bool enabled, const char *code)
{
   (void)index; (void)enabled; (void)code;
}

unsigned retro_get_region(void) { return RETRO_REGION_NTSC; }
