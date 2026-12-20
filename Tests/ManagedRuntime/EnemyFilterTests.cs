using IMao_WinUI.Models;

internal static class EnemyFilterTests
{
    public static void Run(string root, Action<bool, string> check)
    {
        string folder = Path.Combine(root, "enemy-filters");
        Directory.CreateDirectory(Path.Combine(folder, "catalogs"));
        File.WriteAllText(Path.Combine(folder, "catalogs", "catalog-8.json"), """
        [
          {"name":"敌人","children":[
            {"id":"a","name":"A","groupList":["1","2"],"costList":["3"],"growUpList":["41100014","41100024"]},
            {"id":"b","name":"B","groupList":["2"],"costList":["1"],"growUpList":["41100014"]},
            {"id":"c","name":"C","groupList":[],"costList":[],"growUpList":["41100034"]},
            {"id":"d","name":"D","levelList":["轻波级"]},
            {"id":"blocked","name":"blocked","groupList":["7"]},
            {"id":"SP_IconMonsterHead_32036_UI","name":"炽冠","growUpList":["411000244110004000000000"]},
            {"id":"SP_IconMonsterHead_32039_UI","name":"凛冠","growUpList":["411000244110004000000000"]},
            {"id":"SP_IconMonsterHead_32037_UI","name":"羽冠","growUpList":["41100044"]}]},
          {"name":"强敌","children":[{"id":"boss","name":"Boss","groupList":["9"]}]}
        ]
        """);
        string[] ids = ["a","b","c","d","SP_IconMonsterHead_32036_UI","SP_IconMonsterHead_32039_UI",
            "SP_IconMonsterHead_32037_UI","boss"];
        var catalog = MapFilterCatalog.Load(ids.Select(id => new MapFilterSourceItem(id,id,"")),folder,folder);
        var items = catalog.Categories.Single(c => c.Key == EnemyFilter.CategoryKey).Items;
        var options = catalog.EnemyOptions;
        check(items.Count == 7 && catalog.Warnings.Count == 0 && options.Where(o => o.Facet == EnemyFacet.Set)
            .Select(o => o.Id).SequenceEqual(["1","2"]) && options.All(o => o.Facet == EnemyFacet.Cost || File.Exists(o.Icon)),
            "enemy facets only come from approved enemy items and use separate offline icons");
        EnemyOption Find(string key) => options.Single(o => o.Key == key);
        var filter = new EnemyFilter();
        string[] Matches() => items.Where(filter.Matches).Select(i => i.Id).ToArray();
        check(Matches().Length == 7, "unrestricted list keeps untagged enemies");
        filter.Toggle(Find("Set:1"));
        filter.Toggle(Find("Set:2"));
        check(Matches().SequenceEqual(["a","b"]), "union within a facet keeps a multi-set enemy once");
        filter.Toggle(Find("Cost:3"));
        filter.Toggle(Find("Material:41100024"));
        check(Matches().SequenceEqual(["a"]), "all three enemy facets intersect");
        var draft = filter.Copy();
        draft.Clear();
        check(draft.Count == 0 && filter.Count == 4 && Matches().SequenceEqual(["a"]), "reset or cancel a draft without changing applied filters");
        filter.Toggle(Find("Material:41100024"));
        filter.Toggle(Find("Material:41100034"));
        check(Matches().Length == 0, "no match stays empty");
        filter.Clear();
        filter.Toggle(Find("Material:41100034"));
        check(Matches().SequenceEqual(["c"]), "material alone does not require a COST or set");
        filter.Clear();
        filter.Toggle(Find("Material:41100044"));
        check(Matches().SequenceEqual(["SP_IconMonsterHead_32039_UI","SP_IconMonsterHead_32037_UI"]),
            "lossy gladiator IDs are resolved per enemy and repaired upstream values take precedence");
    }
}
