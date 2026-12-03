#pragma once
#include "esp_http_server.h"

namespace openosc::companion::ota {
inline constexpr char AppForm[] = R"html(
<form class="row" id="app-update">
<div><h3>Module application</h3><p class="hint">The module restarts after installation.</p></div>
<div class="fields"><label>ESP32-C3 application image (.bin) <input type="file" accept=".bin" required></label></div>
<button>Update module app</button>
</form>)html";
inline constexpr char RecoveryForm[] = R"html(
<form class="row" id="recovery-update">
<div><h3>Module Recovery</h3><p class="hint">The module application keeps running.</p></div>
<div class="fields"><label>ESP32-C3 Recovery image (.bin) <input type="file" accept=".bin" required></label></div>
<button>Update Recovery</button>
</form>)html";
inline constexpr char UpdateScript[] = R"html(
<div class="upload"><progress id="upload-progress" hidden max="100" value="0"></progress>
<p id="upload-status" role="status" aria-live="polite"></p></div></div>
<script>
const appForm = document.querySelector('#app-update');
const recoveryForm = document.querySelector('#recovery-update');
const progress = document.querySelector('#upload-progress');
const statusLine = document.querySelector('#upload-status');
const pause = ms => new Promise(resolve => setTimeout(resolve, ms));
async function request(path, options, timeout) {
  const controller = new AbortController();
  const timer = setTimeout(() => controller.abort(), timeout);
  try { return await fetch(path, {...options, signal:controller.signal}); }
  finally { clearTimeout(timer); }
}
async function updateStage() {
  try {
    const response = await request('/update/status', {cache:'no-store'}, 2500);
    return response.ok ? await response.text() : '';
  } catch (_) { return ''; } // The wireless interface may be restarting.
}
async function waitFor(expected) {
  for (let attempt = 0; attempt < 30; ++attempt) {
    if (await updateStage() === expected) return true;
    await pause(1000);
  }
  return false;
}
function upload(path, file) {
  return new Promise((resolve, reject) => {
    const request = new XMLHttpRequest();
    request.open('POST', path);
    request.timeout = 180000;
    request.setRequestHeader('Content-Type','application/octet-stream');
    request.upload.onprogress = e => { if (e.lengthComputable) progress.value = 100 * e.loaded / e.total; };
    request.onload = () => request.status === 200 ? resolve(request.responseText) : reject(new Error(request.responseText || 'Upload refused.'));
    request.onerror = request.ontimeout = () => reject(new DOMException(
      "Connection interrupted. Reconnect to the module's Wi-Fi network and reopen the update page to retry.", 'NetworkError'));
    request.send(file);
  });
}
async function install(event, recoveryImage) {
  event.preventDefault();
  const file = event.currentTarget.querySelector('input').files[0];
  if (!file) return;
  const buttons = document.querySelectorAll('button');
  buttons.forEach(button => button.disabled = true);
  progress.value = 0;
  progress.hidden = false;
  try {
    if (!recoveryImage && recoveryForm) {
      statusLine.textContent = 'Starting update mode…';
      // The network can go away before the browser receives the reply to the reboot request.
      const response = await request('/update', {method:'POST', body:file.slice(0, 288)}, 8000).catch(() => null);
      if (response && !response.ok) throw new Error(await response.text());
      if (!await waitFor('recovery')) {
        if (await updateStage() === 'application') throw new Error('The application is still responding. Start the update again.');
        throw new Error("Recovery did not answer. Reconnect to the module's Wi-Fi network and reopen the update page.");
      }
    }
    statusLine.textContent = 'Uploading…';
    statusLine.textContent = await upload(recoveryImage ? '/update/recovery' : '/firmware', file);
    if (!recoveryImage) {
      if (await waitFor('application')) location.reload();
      else statusLine.textContent = "Firmware verified. Reconnect to the module's Wi-Fi network and reopen the admin page to check that the application has started.";
    }
  } catch (error) {
    if (!recoveryImage && error.name === 'NetworkError') {
      statusLine.textContent = 'Connection interrupted. Checking whether the application is responding…';
      if (await waitFor('application')) {
        statusLine.textContent = 'The module application is responding. The upload result could not be confirmed.';
        return;
      }
    }
    statusLine.textContent = error.message;
  } finally {
    buttons.forEach(button => button.disabled = false);
  }
}
appForm.addEventListener('submit', event => install(event, false));
if (recoveryForm) recoveryForm.addEventListener('submit', event => install(event, true));
</script>)html";

inline esp_err_t updateStatus(httpd_req_t *req, const char *stage) {
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, stage);
}

inline esp_err_t updateControls(httpd_req_t *req, bool canUpdateRecovery) {
    // The panel closes after the progress and status line at the start of UpdateScript.
    if (httpd_resp_sendstr_chunk(req, "<div class=\"panel\">") != ESP_OK ||
        httpd_resp_sendstr_chunk(req, AppForm) != ESP_OK ||
        (canUpdateRecovery && httpd_resp_sendstr_chunk(req, RecoveryForm) != ESP_OK)) return ESP_FAIL;
    return httpd_resp_sendstr_chunk(req, UpdateScript);
}
}
