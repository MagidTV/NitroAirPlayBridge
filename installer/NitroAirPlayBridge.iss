#ifndef MyAppVersion
  #define MyAppVersion "1.0.0"
#endif

[Setup]
AppId={{7B6C3E18-9F42-4D88-B21A-6E12C8A9F401}
AppName=Nitro AirPlay Bridge
AppVersion={#MyAppVersion}
AppPublisher=Nitro Stream
AppPublisherURL=https://www.nitro.sarl/
DefaultDirName={autopf}\Nitro AirPlay Bridge
DisableProgramGroupPage=yes
ArchitecturesAllowed=x64compatible
ArchitecturesInstallIn64BitMode=x64compatible
PrivilegesRequired=admin
CloseApplications=force
OutputBaseFilename=NitroAirPlayBridge-Setup-{#MyAppVersion}-x64
LicenseFile=INSTALLER_LICENSE.txt
Compression=lzma2/max
SolidCompression=yes
WizardStyle=modern
UninstallDisplayName=Nitro AirPlay Bridge

[Languages]
Name: "english"; MessagesFile: "compiler:Default.isl"

[Files]
Source: "..\dist\NitroAirPlayBridge.exe"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\airplay2dll.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\dnssd.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\avcodec-62.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\avutil-60.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\swscale-9.dll"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\LICENSE"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\THIRD_PARTY_NOTICES.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\PLAYFAIR-LICENSE-GPL-3.0.md"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\ALAC-LICENSE.txt"; DestDir: "{app}"; Flags: ignoreversion
Source: "..\dist\BRIDGE_README.md"; DestDir: "{app}"; Flags: ignoreversion

[Run]
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""Nitro AirPlay Bridge"""; Flags: runhidden waituntilterminated
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall add rule name=""Nitro AirPlay Bridge"" dir=in action=allow program=""{app}\NitroAirPlayBridge.exe"" enable=yes profile=private"; Flags: runhidden waituntilterminated

[UninstallRun]
Filename: "{sys}\taskkill.exe"; Parameters: "/F /IM NitroAirPlayBridge.exe"; Flags: runhidden waituntilterminated; RunOnceId: "KillNitroAirPlayBridge"
Filename: "{sys}\netsh.exe"; Parameters: "advfirewall firewall delete rule name=""Nitro AirPlay Bridge"""; Flags: runhidden waituntilterminated; RunOnceId: "DeleteFirewallRule"
