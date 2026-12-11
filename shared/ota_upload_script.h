#pragma once

static const char OTA_UPLOAD_SCRIPT[] PROGMEM = R"ota(
<script>
function prepareFirmwareUpdate() {
    return fetch('/update/prepare', {method: 'POST'}).then(function(response) {
        if (!response.ok) throw new Error('Could not prepare the display for updating.');
        // Leave the message readable; the display goes dark once flashing starts.
        return new Promise(function(resolve) { setTimeout(resolve, 3000); });
    });
}
function uploadFirmware(form, event) {
    event.preventDefault();
    var button = form.querySelector('input[type=submit]');
    if (button.disabled) return false;
    button.disabled = true;
    button.value = 'Preparing...';
    prepareFirmwareUpdate().then(function() {
        button.value = 'Flashing...';
        form.submit();
    }).catch(function(error) {
        button.disabled = false;
        button.value = 'Upload & Flash';
        alert(error.message);
    });
    return false;
}
</script>
)ota";
