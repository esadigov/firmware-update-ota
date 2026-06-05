# ota_framework — example integration

A minimal ESP-IDF project that shows how to drop the `ota_framework`
component into an app and bring it online. The app itself is a small
demo (cellular PPP on a LILYGO T-SIM7600G-H, SNTP, a logging clock) —
the parts that matter for reuse are the build wiring, the partition
table, the sdkconfig deltas, and the four lines of C that initialise
the framework.

## Project layout

```
.
├── CMakeLists.txt          # sets PROJECT_VER, then standard project()
├── partitions.csv          # OTA-capable layout (otadata, ota_0/1, ota_nvs)
├── sdkconfig.defaults      # anti-rollback bootloader, mbedTLS, partition offset
├── components/
│   └── ota_framework/      # vendor the component here
└── main/
    ├── CMakeLists.txt      # PRIV_REQUIRES ota_framework + EMBED_TXTFILES CA
    ├── Kconfig.projbuild   # manifest URL, device ID, app-specific knobs
    ├── idf_component.yml   # managed dependencies (transport-specific)
    ├── main.c              # network bring-up → time sync → framework init
    └── server_root_ca.pem  # pinned CA for the update server (not in git)
```

## Adding `ota_framework` to your own ESP-IDF project

1. **Vendor the component.** Copy the `ota_framework/` directory into
   `<your-project>/components/ota_framework/`. ESP-IDF discovers it
   automatically — no `EXTRA_COMPONENT_DIRS` needed.

2. **Use an OTA-capable partition table.** Copy `partitions.csv` to your
   project root, or merge its `otadata`, `ota_0`, `ota_1`, and `ota_nvs`
   entries into your existing one. The framework requires all four.

3. **Apply the sdkconfig deltas.** Append the contents of this project's
   `sdkconfig.defaults` to yours. The required flags are anti-rollback
   bootloader, custom partition table at offset `0x10000`, and the
   mbedTLS content-buffer sizes used by the downloader.

4. **Set a stable project version.** Add `set(PROJECT_VER "0.1.0")`
   above `project(...)` in your top-level `CMakeLists.txt`. The framework
   compares this string against the manifest; without it you get the git
   commit hash, which won't match.

5. **Link and embed the CA.** In `main/CMakeLists.txt`, add
   `ota_framework` to `PRIV_REQUIRES` and `EMBED_TXTFILES
   "server_root_ca.pem"`. Drop the PEM of the CA that signs your update
   server's TLS cert at `main/server_root_ca.pem`:

   ```bash
   openssl s_client -showcerts -connect updates.example.com:443 </dev/null 2>/dev/null \
     | awk '/BEGIN CERTIFICATE/,/END CERTIFICATE/' > main/server_root_ca.pem
   ```

6. **Bring up the network yourself.** The framework is transport-agnostic
   — it only needs an `esp_netif_t *` with a working internet path
   (Wi-Fi, cellular PPP, Ethernet, whatever you have). Sync system time
   (SNTP, or `AT+CCLK?` on cellular) before initialising, or TLS will
   reject the server cert.

7. **Initialise and start.** From `app_main`, after the netif is up and
   the clock is set:

   ```c
   #include "ota_framework.h"

   extern const char server_root_ca_pem_start[] asm("_binary_server_root_ca_pem_start");

   static esp_err_t health_check_cb(void *ctx) {
       // Return ESP_OK once you're satisfied the new image works.
       return ESP_OK;
   }

   ota_framework_config_t cfg = {
       .manifest_url       = "https://updates.example.com/manifest",
       .device_id          = "my-device-001",
       .server_root_ca_pem = server_root_ca_pem_start,
       .health_check_cb    = health_check_cb,
       .netif              = my_netif,
       // optional: check_interval_s, event_cb, user_ctx, health_timeout_s
   };
   ESP_ERROR_CHECK(ota_framework_init(&cfg));
   ESP_ERROR_CHECK(ota_framework_start());
   ```

   Full API in [`components/ota_framework/include/ota_framework.h`](components/ota_framework/include/ota_framework.h).
