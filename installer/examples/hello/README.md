# hello: smallest possible bundle

Installs one harmless text file to `/home/meego/gdh-hello/hello.txt`.

    python3 installer/host/gdh-bundle build installer/examples/hello \
        --key <your signing key> --out hello-0.1.0.gdhb

As shipped, `profile.example.json` is made up and has `vehicle_proven`
set to `false`, so every unit refuses it. The unit test copies this directory, swaps in a fake-root profile
and runs the full build, verify, install, uninstall cycle.
