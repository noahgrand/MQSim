# Run with Windows PowerShell 5.1. No simulator run is required.
# Read the committed raw results. Recreate the three overview charts.
param(
    [string]$ResultsFile = (Join-Path $PSScriptRoot '../../temperature-aware-benchmark-results.csv')
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms.DataVisualization
Add-Type -AssemblyName System.Drawing

$rows = @(Import-Csv -LiteralPath $ResultsFile)
if ($rows.Count -ne 12) { throw 'Expected the 12 recorded benchmark runs.' }
$culture = [System.Globalization.CultureInfo]::InvariantCulture
$workloads = @('RANDOM_HOTCOLD', 'RANDOM_UNIFORM')
$labels = @('Hot/cold writes', 'Uniform writes')

function Get-Mean([string]$workload, [bool]$enabled, [string]$column) {
    $selected = @($rows | Where-Object {
        $_.workload -eq $workload -and $_.enabled -eq $enabled.ToString()
    })
    if ($selected.Count -ne 3) { throw "Expected three seeds for $workload / $enabled." }
    $sum = 0.0
    foreach ($row in $selected) {
        if ($row.drain_verified -ne 'True') { throw 'A run has no verified drain.' }
        $sum += [double]::Parse($row.$column, $culture)
    }
    return $sum / $selected.Count
}

function Save-ComparisonChart(
    [string]$column, [string]$title, [string]$subtitle, [string]$axisTitle,
    [double]$maximum, [double]$interval, [string]$format, [string]$filename
) {
    $chart = New-Object System.Windows.Forms.DataVisualization.Charting.Chart
    try {
        $chart.Width = 1200
        $chart.Height = 570
        $chart.BackColor = [System.Drawing.Color]::White
        $chart.AntiAliasing = 'All'
        $chart.TextAntiAliasingQuality = 'High'

        $heading = $chart.Titles.Add($title)
        $heading.Font = New-Object System.Drawing.Font('Segoe UI', 21, [System.Drawing.FontStyle]::Bold)
        $heading.ForeColor = [System.Drawing.ColorTranslator]::FromHtml('#0f172a')
        $subheading = $chart.Titles.Add($subtitle)
        $subheading.Font = New-Object System.Drawing.Font('Segoe UI', 12)
        $subheading.ForeColor = [System.Drawing.ColorTranslator]::FromHtml('#475569')

        $area = New-Object System.Windows.Forms.DataVisualization.Charting.ChartArea 'Comparison'
        $area.BackColor = [System.Drawing.Color]::White
        $area.AxisY.Minimum = 0
        $area.AxisY.Maximum = $maximum
        $area.AxisY.Interval = $interval
        $area.AxisY.Title = $axisTitle
        $area.AxisY.TitleFont = New-Object System.Drawing.Font('Segoe UI', 13)
        $area.AxisY.LabelStyle.Font = New-Object System.Drawing.Font('Segoe UI', 11)
        $area.AxisY.LabelStyle.Format = $(if ($column -eq 'total_waf') { '0.0' } else { '#,0' })
        $area.AxisY.MajorGrid.LineColor = [System.Drawing.ColorTranslator]::FromHtml('#e2e8f0')
        $area.AxisY.LineColor = [System.Drawing.ColorTranslator]::FromHtml('#94a3b8')
        $area.AxisX.Interval = 1
        $area.AxisX.MajorGrid.Enabled = $false
        $area.AxisX.MajorTickMark.Enabled = $false
        $area.AxisX.LabelStyle.Font = New-Object System.Drawing.Font('Segoe UI', 13)
        $area.AxisX.LineColor = [System.Drawing.ColorTranslator]::FromHtml('#94a3b8')
        $chart.ChartAreas.Add($area)

        $legend = New-Object System.Windows.Forms.DataVisualization.Charting.Legend
        $legend.Docking = 'Bottom'
        $legend.Alignment = 'Center'
        $legend.Font = New-Object System.Drawing.Font('Segoe UI', 12)
        $chart.Legends.Add($legend)

        foreach ($enabled in @($false, $true)) {
            $name = $(if ($enabled) { 'Placement enabled' } else { 'Placement disabled' })
            $series = New-Object System.Windows.Forms.DataVisualization.Charting.Series $name
            $series.ChartType = 'Column'
            $series.ChartArea = 'Comparison'
            $series.Color = [System.Drawing.ColorTranslator]::FromHtml($(if ($enabled) { '#0f766e' } else { '#64748b' }))
            $series.IsValueShownAsLabel = $true
            $series.Font = New-Object System.Drawing.Font('Segoe UI', 12, [System.Drawing.FontStyle]::Bold)
            $series.LabelForeColor = [System.Drawing.ColorTranslator]::FromHtml('#0f172a')
            $series['PixelPointWidth'] = '92'
            for ($i = 0; $i -lt $workloads.Count; $i++) {
                $value = Get-Mean $workloads[$i] $enabled $column
                $index = $series.Points.AddXY($labels[$i], $value)
                $series.Points[$index].Label = $value.ToString($format, $culture)
            }
            $chart.Series.Add($series)
        }

        $chart.SaveImage((Join-Path $PSScriptRoot $filename), 'Png')
        Write-Output "Created $filename"
    } finally {
        $chart.Dispose()
    }
}

Save-ComparisonChart 'total_waf' 'Write amplification' `
    'Mean of three seeds | Verified drained endpoints | Lower values are better' `
    'Physical bytes per host write byte' 2.5 0.5 '0.0000' 'write-amplification.png'

Save-ComparisonChart 'gc_copied_pages' 'Pages copied by garbage collection' `
    'Mean of three seeds | Includes scheduled mapping copies | Lower values are better' `
    'Copied pages per run' 150000 25000 '#,0' 'gc-copies.png'

Save-ComparisonChart 'unused_frontier_pages' 'Unused space in open frontiers' `
    'Final snapshot | Each page holds 4096 bytes | These values are not peak space costs' `
    'Unused pages' 160 40 '0.00' 'unused-frontier-pages.png'
