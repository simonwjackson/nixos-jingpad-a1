# Can somebody log in to a system over SSH with a key? null when yes, else the
# reason as text. The tablet has no other way in when its screen stays black, so
# the root image does not build without one (./root-image.nix).
#
# It reads the declared users and the settings of services.openssh. It does not
# know keys that come from somewhere else (AuthorizedKeysCommand, certificates).
{ lib, config }:
let
  ssh = config.services.openssh;
  setting =
    name: default: if ssh.settings.${name} or null == null then default else ssh.settings.${name};
  isNo = value: value == false || value == "no";

  shellOf = user: if user.shell ? shellPath then user.shell.shellPath else toString user.shell;
  hasShell =
    user:
    !(lib.any (suffix: lib.hasSuffix suffix (shellOf user)) [
      "/nologin"
      "/false"
    ]);
  hasKey =
    user: user.openssh.authorizedKeys.keys != [ ] || user.openssh.authorizedKeys.keyFiles != [ ];

  # An entry of AllowUsers and the like: "name", or "name@host". A pattern with
  # * or ? counts as a match for Allow and as no match for Deny.
  names = map (entry: lib.head (lib.splitString "@" entry));
  isPattern = name: lib.hasInfix "*" name || lib.hasInfix "?" name;
  allowed = list: mine: list == null || lib.any (n: isPattern n || lib.elem n mine) (names list);
  denied = list: mine: list != null && lib.any (n: lib.elem n mine) (names list);
  groupsOf =
    user:
    [ user.group ]
    ++ user.extraGroups
    ++ lib.attrNames (lib.filterAttrs (_: group: lib.elem user.name group.members) config.users.groups);

  canLogIn =
    user:
    (user.enable or true)
    && hasKey user
    && hasShell user
    && (user.uid != 0 || !(isNo (setting "PermitRootLogin" "prohibit-password")))
    && allowed (setting "AllowUsers" null) [ user.name ]
    && allowed (setting "AllowGroups" null) (groupsOf user)
    && !(denied (setting "DenyUsers" null) [ user.name ])
    && !(denied (setting "DenyGroups" null) (groupsOf user));
  users = lib.attrValues config.users.users;
in
if !ssh.enable then
  "Nobody can log in to this system over SSH: services.openssh.enable is false."
else if isNo (setting "PubkeyAuthentication" true) then
  "Nobody can log in to this system over SSH: services.openssh.settings.PubkeyAuthentication is off."
else if !(lib.any canLogIn users) then
  "Nobody can log in to this system over SSH: no user that may log in has a key. "
  + "Add yours, for example users.users.root.openssh.authorizedKeys.keys = [ \"ssh-ed25519 ...\" ];"
else
  null
