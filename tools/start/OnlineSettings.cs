using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Net;
using System.Net.Security;
using System.Security.Cryptography;
using System.Security.Cryptography.X509Certificates;
using System.Web.Script.Serialization;
using System.Xml;

namespace CrossCrease.Nhl17
{
    static partial class Program
    {
        const string SettingsRoute = "/crosscrease/nhl17/CUSA04326/1.08/settings";
        const int SettingsLimit = 8192;
        // CUSA04326 01.08 integer preset tables, Competitive column only.
        static readonly Dictionary<string, int> CompetitiveSlots = new Dictionary<string, int> {
            { "_PLAYER_SPEED_HUMAN", 0x40406a8 },
            { "_PLAYER_SPEED_CPU", 0x4040698 },
            { "AccelerationLevel", 0x40402e8 },
            { "AccelerationLevelCPU", 0x40402f8 },
            { "_PLAYER_AGILITY_HUMAN", 0x40406c8 },
            { "_PLAYER_AGILITY_CPU", 0x40406b8 },
            { "FatigueLevel", 0x4040268 },
            { "FatigueEffectLevelCPU", 0x40402c8 },
            { "FatigueRecoveryLevel", 0x40402b8 },
            { "FatigueRecoveryLevelCPU", 0x40402d8 },
            { "_SKATING_PENALTY_HUMAN", 0x4040858 },
            { "_SKATING_PENALTY_CPU", 0x4040848 },
            { "_BACK_SKATING_PENALTY", 0x4040ac8 },
            { "_HUSTLE_EFFECT", 0x40406d8 },
            { "WristShotAccuracyLevel", 0x4040388 },
            { "WristShotAccuracyLevelCPU", 0x4040398 },
            { "WristShotPowerLevel", 0x40403a8 },
            { "WristShotPowerLevelCPU", 0x40403b8 },
            { "SlapShotAccuracyLevel", 0x40403c8 },
            { "SlapShotAccuracyLevelCPU", 0x40403d8 },
            { "SlapShotPowerLevel", 0x40403e8 },
            { "SlapShotPowerLevelCPU", 0x40403f8 },
            { "OneTimerAccuracyLevel", 0x4040598 },
            { "OneTimerAccuracyLevelCPU", 0x40405a8 },
            { "PassAssistLevel", 0x4040408 },
            { "_PASS_SPEED_MIN", 0x4040b28 },
            { "PassSpeedLevel", 0x4040418 },
            { "SaucerPassSpeedLevel", 0x4040448 },
            { "PassAccuracyLevel", 0x4040428 },
            { "PassAccuracyLevelCPU", 0x4040438 },
            { "PassInterceptionLevel", 0x4040458 },
            { "PassInterceptionLevelCPU", 0x4040468 },
            { "PassReceptionLevel", 0x4040478 },
            { "PassReceptionLevelCPU", 0x4040488 },
            { "_PASS_RECEPTION_REACTION_HUMAN", 0x4040878 },
            { "_PASS_RECEPTION_REACTION_CPU", 0x4040868 },
            { "_PASS_RECEPTION_PUCK_CONTROL_EFFECT_HUMAN", 0x4040898 },
            { "_PASS_RECEPTION_PUCK_CONTROL_EFFECT_CPU", 0x4040888 },
            { "_PASS_RECEPTION_PUCK_SPEED_EFFECT_HUMAN", 0x40408b8 },
            { "_PASS_RECEPTION_PUCK_SPEED_EFFECT_CPU", 0x40408a8 },
            { "_PASS_RECEPTION_PICKUP_TYPE_EFFECT_HUMAN", 0x40408d8 },
            { "_PASS_RECEPTION_PICKUP_TYPE_EFFECT_CPU", 0x40408c8 },
            { "_PASS_RECEPTION_BOUNCE_SPIN_EFFECT_HUMAN", 0x40408f8 },
            { "_PASS_RECEPTION_BOUNCE_SPIN_EFFECT_CPU", 0x40408e8 },
            { "GoalieReactionLevel", 0x4040618 },
            { "GoalieReactionLevelCPU", 0x4040628 },
            { "_GOALIE_CROSS_CREASE_REACTION_HUMAN", 0x40409f8 },
            { "_GOALIE_CROSS_CREASE_REACTION_CPU", 0x40409e8 },
            { "_GOALIE_DEFLECTION_REACTION_HUMAN", 0x4040a18 },
            { "_GOALIE_DEFLECTION_REACTION_CPU", 0x4040a08 },
            { "GoalieScreenEffectLevel", 0x4040558 },
            { "GoalieScreenEffectLevelCPU", 0x4040568 },
            { "_GOALIE_SCREEN_PERSISTENCE_HUMAN", 0x4040a38 },
            { "_GOALIE_SCREEN_PERSISTENCE_CPU", 0x4040a28 },
            { "GoaliePassFrequencyLevel", 0x4040518 },
            { "GoalieCoverPuckFrequencyLevel", 0x4040528 },
        };

        static string SettingsHash(byte[] bytes)
        {
            using (var hash = SHA256.Create())
                return BitConverter.ToString(hash.ComputeHash(bytes)).Replace("-", "").ToLowerInvariant();
        }

        static int ValidateSettings(byte[] bytes, out Dictionary<string, object> values)
        {
            var json = new JavaScriptSerializer { MaxJsonLength = SettingsLimit, RecursionLimit = 4 };
            var doc = json.Deserialize<Dictionary<string, object>>(Utf8.GetString(bytes));
            if (doc.Count != 6 || !Equals(doc["schema"], 1) || !Equals(doc["game"], "nhl17") ||
                !Equals(doc["title"], "CUSA04326") || !Equals(doc["version"], "1.08") ||
                !(doc["generation"] is int) || (int)doc["generation"] < 1)
                throw new InvalidDataException();
            values = (Dictionary<string, object>)doc["values"];
            if (values.Count != CompetitiveSlots.Count) throw new InvalidDataException();
            foreach (string key in CompetitiveSlots.Keys)
            {
                object value;
                if (!values.TryGetValue(key, out value) || !(value is int) ||
                    (int)value < 0 || (int)value > (key == "_HUSTLE_EFFECT" ? 1 : 100))
                    throw new InvalidDataException();
            }
            if ((int)values["_PASS_SPEED_MIN"] > (int)values["PassSpeedLevel"])
                throw new InvalidDataException();
            return (int)doc["generation"];
        }

        static HttpWebResponse SettingsResponse(HttpWebRequest request)
        {
            try { return (HttpWebResponse)request.GetResponse(); }
            catch (WebException e)
            {
                var response = e.Response as HttpWebResponse;
                if (response != null && response.StatusCode == HttpStatusCode.NotModified) return response;
                throw;
            }
        }

        static byte[] RefreshSettings(Uri endpoint, string identity, X509Certificate2 ca, string path,
                                      bool forLaunch = false)
        {
            var request = (HttpWebRequest)WebRequest.Create(endpoint);
            request.Host = identity;
            request.AllowAutoRedirect = false;
            request.Proxy = null;
            request.KeepAlive = false;
            request.Timeout = request.ReadWriteTimeout = 5000;
            request.ServerCertificateValidationCallback = (sender, certificate, chain, errors) =>
                (errors & ~SslPolicyErrors.RemoteCertificateChainErrors) == 0 && IssuedBy(certificate, ca);
            byte[] cached = null;
            if (File.Exists(path) && new FileInfo(path).Length <= SettingsLimit)
            {
                cached = File.ReadAllBytes(path);
                request.Headers[HttpRequestHeader.IfNoneMatch] = "\"" + SettingsHash(cached) + "\"";
            }

            using (var response = SettingsResponse(request))
            {
                bool apply = response.Headers["X-CrossCrease-Competitive"] == "launch";
                if (response.StatusCode == HttpStatusCode.NotModified)
                {
                    if (cached == null || response.Headers["ETag"] != request.Headers[HttpRequestHeader.IfNoneMatch])
                        throw new InvalidDataException();
                    return forLaunch && apply ? cached : null;
                }
                if (response.StatusCode == HttpStatusCode.NoContent)
                {
                    if (File.Exists(path)) File.Delete(path);
                    return null;
                }
                if (response.StatusCode != HttpStatusCode.OK || response.ContentLength < 1 ||
                    response.ContentLength > SettingsLimit || response.ContentType != "application/json")
                    throw new InvalidDataException();
                byte[] bytes;
                using (var reader = new BinaryReader(response.GetResponseStream()))
                    bytes = reader.ReadBytes((int)response.ContentLength);
                if (bytes.Length != response.ContentLength || response.Headers["ETag"] != "\"" + SettingsHash(bytes) + "\"")
                    throw new InvalidDataException();
                Dictionary<string, object> values;
                int generation = ValidateSettings(bytes, out values);
                Directory.CreateDirectory(Path.GetDirectoryName(path));
                string temp = path + "." + Guid.NewGuid().ToString("N") + ".tmp";
                try
                {
                    File.WriteAllBytes(temp, bytes);
                    if (File.Exists(path)) File.Replace(temp, path, null);
                    else File.Move(temp, path);
                }
                finally { if (File.Exists(temp)) File.Delete(temp); }
                Log("Downloaded CrossCrease settings #" + generation + " for NHL 17 1.08.");
                return forLaunch && apply ? bytes : null;
            }
        }

        static bool PackageMatches(string folder, bool update)
        {
            string path = Path.Combine(folder, "sce_sys", "param.sfo");
            if (!File.Exists(path) || new FileInfo(path).Length > 65536) return false;
            using (var file = new BinaryReader(File.OpenRead(path)))
            {
                if (file.ReadUInt32() != 0x46535000) return false;
                file.ReadUInt32();
                int keys = file.ReadInt32(), values = file.ReadInt32(), count = file.ReadInt32();
                if (count < 1 || count > 512 || keys < 20 + 16 * count ||
                    values <= keys || values > file.BaseStream.Length) return false;
                bool title = false, version = false;
                for (int i = 0; i < count; ++i)
                {
                    file.BaseStream.Position = 20 + i * 16;
                    int key = keys + file.ReadUInt16();
                    if (file.ReadUInt16() != 0x204) continue;
                    int size = file.ReadInt32();
                    file.ReadInt32();
                    long start = values + (long)file.ReadUInt32();
                    if (key >= values || size < 1 || size > 16 || start + size > file.BaseStream.Length) continue;
                    file.BaseStream.Position = key;
                    string name = Utf8.GetString(file.ReadBytes(Math.Min(10, values - key))).Split('\0')[0];
                    file.BaseStream.Position = start;
                    string value = Utf8.GetString(file.ReadBytes(size)).TrimEnd('\0');
                    if (name == "TITLE_ID") title = value == "CUSA04326";
                    if (name == "APP_VER") version = value == "01.08";
                }
                return title && (!update || version);
            }
        }

        static string SettingsPath(string data, Uri endpoint)
        {
            string server = SettingsHash(Utf8.GetBytes(endpoint.AbsoluteUri));
            return Path.Combine(data, "online-settings", "nhl17", "CUSA04326", "1.08", server + ".json");
        }

        static XmlElement CompetitiveSettings(string game, string data, string address,
                                              string identity, string certificate)
        {
            try
            {
                var endpoint = new Uri(address + SettingsRoute);
                if (endpoint.Scheme != "https" || String.IsNullOrEmpty(identity)) return null;
                string folder = File.Exists(game) ? Path.GetDirectoryName(game) : game.TrimEnd('\\', '/');
                if (!PackageMatches(folder, false) || !PackageMatches(folder + "-UPDATE", true) ||
                    !File.Exists(Path.Combine(folder + "-UPDATE", "eboot.bin"))) return null;
                ServicePointManager.SecurityProtocol = SecurityProtocolType.Tls12;
                byte[] bytes;
                using (var ca = new X509Certificate2(certificate))
                    bytes = RefreshSettings(endpoint, identity, ca, SettingsPath(data, endpoint), true);
                if (bytes == null) return null;
                Dictionary<string, object> values;
                int generation = ValidateSettings(bytes, out values);
                var doc = new XmlDocument();
                var metadata = doc.CreateElement("Metadata");
                metadata.SetAttribute("Name", "CrossCrease Competitive");
                metadata.SetAttribute("AppVer", "01.08");
                metadata.SetAttribute("AppElf", "eboot.bin");
                metadata.SetAttribute("isEnabled", "true");
                var list = metadata.AppendChild(doc.CreateElement("PatchList"));
                foreach (var slot in CompetitiveSlots)
                {
                    var item = doc.CreateElement("Line");
                    item.SetAttribute("Type", "bytes32");
                    item.SetAttribute("Address", "0x" + (slot.Value + 0x400000).ToString("x", CultureInfo.InvariantCulture));
                    item.SetAttribute("Value", ((int)values[slot.Key]).ToString(CultureInfo.InvariantCulture));
                    list.AppendChild(item);
                }
                Log("Selected Competitive settings #" + generation + " for this session.");
                return metadata;
            }
            catch (WebException e)
            {
                if (e.Response != null) e.Response.Dispose();
                Log("Competitive settings unavailable. Keeping game defaults.");
            }
            catch (Exception) { Log("Competitive settings invalid. Keeping game defaults."); }
            return null;
        }

        static void WatchSettings(Process process, string address, string identity, string certificate, string data)
        {
            try
            {
                var endpoint = new Uri(address + SettingsRoute);
                if (endpoint.Scheme != "https" || String.IsNullOrEmpty(identity)) return;
                ServicePointManager.SecurityProtocol = SecurityProtocolType.Tls12;
                string path = SettingsPath(data, endpoint);
                while (!process.HasExited)
                {
                    process.Refresh();
                    string title = process.MainWindowTitle;
                    if (title.StartsWith("CrossCrease/nhl17 v.", StringComparison.Ordinal) &&
                        title.Contains(" | CUSA04326 - ") && title.Contains("<01.08>")) break;
                    if (process.WaitForExit(1000)) return;
                }
                using (var ca = new X509Certificate2(certificate))
                {
                    bool warned = false;
                    while (!process.HasExited)
                    {
                        try
                        {
                            RefreshSettings(endpoint, identity, ca, path);
                            warned = false;
                        }
                        catch (WebException e)
                        {
                            using (var reply = e.Response as HttpWebResponse)
                            {
                                if (reply != null && reply.StatusCode == HttpStatusCode.NotFound) return;
                                if (!warned) Log("Settings download unavailable (" + e.Status + "). Will retry.");
                                warned = true;
                            }
                        }
                        catch (Exception)
                        {
                            if (!warned) Log("Could not validate or cache online settings. Will retry.");
                            warned = true;
                        }
                        if (process.WaitForExit(30000)) return;
                    }
                }
            }
            catch (Exception) { Log("Online settings check unavailable."); }
        }
    }
}
