#include "graph.hpp"

#include <algorithm>
#include <string>

// A lane: the commit its line is heading for (empty: free) and the line's colour.
struct Lane
{
    std::string hash;
    unsigned char color = 0;
};

static void add_edge(GraphRow& row, int from_lane, int to_lane, unsigned char color,
    bool is_lower)
{
    GraphEdge edge;
    edge.from_lane = (short)from_lane;
    edge.to_lane = (short)to_lane;
    edge.color = color;
    edge.is_lower = is_lower;
    row.edges.push_back(edge);
}

// The leftmost free lane other than skip, or a new one on the right.
static int take_free_lane(std::vector<Lane>& lanes, int skip)
{
    for (int i = 0; i < (int)lanes.size(); i++)
    {
        if (i != skip && lanes[i].hash.empty())
        {
            return i;
        }
    }
    lanes.push_back(Lane());
    return (int)lanes.size() - 1;
}

static int find_lane(const std::vector<Lane>& lanes, const std::string& hash)
{
    for (int i = 0; i < (int)lanes.size(); i++)
    {
        if (lanes[i].hash == hash)
        {
            return i;
        }
    }
    return -1;
}

void graph_build(const std::vector<CommitInfo>& commits, std::vector<GraphRow>& rows,
    int& lane_count)
{
    rows.clear();
    rows.reserve(commits.size());
    lane_count = 0;
    std::vector<Lane> lanes;
    int next_color = 0;
    // Lanes that started in this row's lower half: no straight line through them yet
    std::vector<char> is_new;

    for (const CommitInfo& commit : commits)
    {
        GraphRow row;

        // The commit's lane: the leftmost line heading for it, or a new line (a branch tip)
        int lane = find_lane(lanes, commit.full_hash);
        bool has_line_above = lane >= 0;
        if (lane < 0)
        {
            lane = take_free_lane(lanes, -1);
            lanes[lane].hash = commit.full_hash;
            lanes[lane].color = (unsigned char)(next_color++ % GRAPH_COLOR_COUNT);
        }
        row.lane = (short)lane;
        row.color = lanes[lane].color;

        // Upper half: lines heading for this commit join its dot; the others pass straight
        for (int i = 0; i < (int)lanes.size(); i++)
        {
            if (lanes[i].hash.empty())
            {
                continue;
            }
            if (lanes[i].hash != commit.full_hash)
            {
                add_edge(row, i, i, lanes[i].color, false);
            }
            else if (i != lane)
            {
                add_edge(row, i, lane, lanes[i].color, false);
                lanes[i].hash.clear();
            }
            else if (has_line_above)
            {
                add_edge(row, i, i, lanes[i].color, false);
            }
        }

        // Lower half: the first parent continues the commit's line; other parents get lines
        // of their own, or join a line already heading for them
        is_new.assign(lanes.size(), 0);
        if (commit.parents.empty())
        {
            lanes[lane].hash.clear(); // a root commit: its line ends here
        }
        else
        {
            lanes[lane].hash = commit.parents[0];
            add_edge(row, lane, lane, lanes[lane].color, true);
        }
        for (size_t p = 1; p < commit.parents.size(); p++)
        {
            int target = find_lane(lanes, commit.parents[p]);
            if (target < 0)
            {
                target = take_free_lane(lanes, lane);
                lanes[target].hash = commit.parents[p];
                lanes[target].color = (unsigned char)(next_color++ % GRAPH_COLOR_COUNT);
                is_new.resize(lanes.size(), 0);
                is_new[target] = 1;
            }
            add_edge(row, lane, target, lanes[target].color, true);
        }
        for (int i = 0; i < (int)lanes.size(); i++)
        {
            if (i != lane && !lanes[i].hash.empty() && !is_new[i])
            {
                add_edge(row, i, i, lanes[i].color, true);
            }
        }

        lane_count = std::max(lane_count, (int)lanes.size());
        while (!lanes.empty() && lanes.back().hash.empty())
        {
            lanes.pop_back(); // free lanes on the right take no room
        }
        rows.push_back(row);
    }
}
