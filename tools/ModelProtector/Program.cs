using System.Security.Cryptography;

internal static class Program
{
    [STAThread]
    static int Main(string[] args)
    {
        if (args.Length > 0)
        {
            try
            {
                var publisher = new Publisher(args[1]);
                switch (args[0])
                {
                    case "init": publisher.Init(args[2]); break;
                    case "encrypt": publisher.Encrypt(args[2], args[3]); break;
                    case "verify": publisher.Verify(args[2]); break;
                    case "issue-batch" when args.Length >= 5: publisher.IssueBatch(args[4..], Publisher.Request(args[2]), args[3]); break;
                    case "issue" when args.Length == 5: publisher.Issue(args[2], Publisher.Request(args[3]), args[4]); break;
                    default: return 2;
                }
                return 0;
            }
            catch (Exception e) { Console.Error.WriteLine(e.Message); return 1; }
        }
        ApplicationConfiguration.Initialize();
        var app = new Publisher(Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "Native3DGS", "Publisher"));
        using var form = new Form { Text = "Native3DGS Model Protector", ClientSize = new Size(610, 330),
            StartPosition = FormStartPosition.CenterScreen, Font = new Font("Microsoft YaHei UI", 10), MaximizeBox = false, FormBorderStyle = FormBorderStyle.FixedSingle };
        var title = new Label { Text = "Native3DGS  /  模型发布", Font = new Font(form.Font.FontFamily, 16, FontStyle.Bold), AutoSize = true, Location = new Point(24, 20) };
        var status = new Label { Text = "首次使用请导出发布公钥，并将其部署到查看器。", AutoEllipsis = true, Bounds = new Rectangle(26, 246, 560, 65) };
        var bar = new ProgressBar { Bounds = new Rectangle(26, 220, 556, 9) };
        form.Controls.AddRange([title, status, bar]);
        string? Pick(string filter, string? name = null)
        {
            using FileDialog dialog = name == null ? new OpenFileDialog() : new SaveFileDialog { FileName = name, OverwritePrompt = false };
            dialog.Filter = filter;
            return dialog.ShowDialog(form) == DialogResult.OK ? dialog.FileName : null;
        }
        const string encrypted = "加密模型|*.eply;*.espz";
        string[] labels = ["初始化 / 导出发布公钥", "加密 PLY 或 SPZ", "校验加密模型", "签发设备许可证（可多选）"];
        for (int i = 0; i < labels.Length; i++)
        {
            int index = i;
            var button = new Button { Text = labels[i], Bounds = new Rectangle(26 + i % 2 * 286, 77 + i / 2 * 65, 270, 52) };
            form.Controls.Add(button);
            button.Click += async (_, _) =>
            {
                try
                {
                    using var models = new OpenFileDialog { Multiselect = true, Filter = encrypted, Title = "选择要授权给同一设备的模型" };
                    if (index == 3 && models.ShowDialog(form) != DialogResult.OK) return;
                    var inputs = models.FileNames;
                    var input = index == 3 ? inputs[0] : index == 0 ? Pick("发布公钥|*.gspub", "publisher.gspub") : Pick(index == 1 ? "模型|*.ply;*.spz" : encrypted);
                    if (input == null) return;
                    byte[] device = [];
                    if (index == 3)
                    {
                        var request = Pick("设备请求|*.gsreq");
                        if (request == null) return;
                        device = Publisher.Request(request);
                        if (MessageBox.Show(form, $"即将为 {inputs.Length} 个模型签发永久授权，请核对设备 SHA-256 指纹。\n" + Convert.ToHexString(SHA256.HashData(device)), "确认设备", MessageBoxButtons.OKCancel) != DialogResult.OK) return;
                    }
                    using var folder = new FolderBrowserDialog { Description = "选择保存位置，将自动新建批量许可子目录" };
                    bool batch = inputs.Length > 1;
                    if (batch && folder.ShowDialog(form) != DialogResult.OK) return;
                    var output = batch ? Path.Combine(folder.SelectedPath, $"Licenses-{DateTime.Now:yyyyMMdd-HHmmss-fff}") : index switch {
                        1 => Pick(encrypted, Path.ChangeExtension(input, ".e" + Path.GetExtension(input)[1..].ToLowerInvariant())),
                        3 => Pick("模型许可|*.gslic", Path.ChangeExtension(input, ".gslic")),
                        _ => input };
                    if (output == null) return;
                    form.Enabled = false; bar.Value = 0; status.Text = "处理中…";
                    var progress = new Progress<int>(value => bar.Value = value);
                    await Task.Run(() => {
                        switch (index)
                        {
                            case 0: app.Init(output); break;
                            case 1: app.Encrypt(input, output, progress); break;
                            case 2: app.Verify(input); break;
                            case 3 when batch: app.IssueBatch(inputs, device, output, progress); break;
                            case 3: app.Issue(input, device, output); break;
                        }
                    });
                    bar.Value = 100; status.Text = batch ? $"已签发 {inputs.Length} 份许可证  {output}" : "已完成  " + output;
                }
                catch (Exception e) { status.Text = "未完成  " + e.Message; }
                finally { form.Enabled = true; }
            };
        }
        Application.Run(form);
        return 0;
    }
}
