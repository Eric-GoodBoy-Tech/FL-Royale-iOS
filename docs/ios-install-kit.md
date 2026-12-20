# Install FL Royale iOS

This kit includes the app and its matching runtime. Keep the extracted folder together.
Use a Mac with Xcode, Python 3.12 or newer and a paired iPhone.

For an upgrade, **use the same App ID and keep the existing app installed**.
Back up your replays before updating. Use the installer in this kit. Some older
installers can erase saved data when replacing the runtime.

## Verify the download

Compare the ZIP's SHA-256 with the release checksum before extracting it.
In the extracted folder, run the following commands.

```sh
shasum -a 256 -c SHA256SUMS
xcrun devicectl list devices
security find-identity -v -p codesigning
```

Stop if any checksum fails. You need an Apple Development identity in your
Keychain and a valid profile for an explicit App ID that covers your device
and signing certificate.

## Sign and install

Replace the example values below. Choose a new output path for the signed app.

```sh
PROFILE="$HOME/Downloads/your-profile.mobileprovision"
CERT_SHA1="your signing certificate SHA-1"
UDID="your iPhone UDID"
SIGNED_APP="$PWD/Signed.app"

python3 scripts/ios-device.py sign ipa/*.ipa \
  --profile "$PROFILE" --identity "$CERT_SHA1" --out "$SIGNED_APP"
python3 scripts/ios-device.py install "$SIGNED_APP" --device "$UDID" --kit .
```

To use your own build, replace `ipa/*.ipa` with the path to your `NR.app`.
Wait for the installer to finish before opening the app. It checks the runtime
locally and reads back the fingerprint and asset index on the phone.
If the connection drops, reconnect the phone and rerun the install command.
